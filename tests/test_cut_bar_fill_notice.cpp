#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// An order fills at the opening of a chart's bar, and its notice sends two more at market. One
// trades at once, by execute_current. The other one "waits for the next of these rounds", the
// one behind the bar's closing calculation or the next opening. Both have "the time of that
// opening, whatever ended the bar" (docs/pages/native-engine.md). So all of it is the same where
// a close, a break, a listed early end or a missing input cuts the bar short, and so it is for a
// script that calculates behind its fills: its second order trades at the same place of either
// bar. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
constexpr Stamp step = 30 * minute;  // from one input to the next
constexpr int monday = 20350205;     // the date as a run lists it

// UTC. Day 0 is that Monday.
constexpr Stamp at(int day, int hhmm) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// The inputs of one bar of the chart are alike, so a bar with one of them looks like one with two:
// it opens at `base`, goes up by 3 and down by 2, and closes 1 above its opening.
double base(Stamp time) { return 100.0 + 10.0 * static_cast<double>((time - at(0, 930)) / hour); }

struct Stretch {
    int from, to;
};

struct Case {
    const char* name;
    const char* hours;
    const char* short_monday;  // Monday's own hours, where the run lists it
    std::vector<Stretch> inputs;
    int before, open;          // the bar whose opening the first order reaches, and the one before it
    Stamp next;                // where the bar behind it opens
    bool live = true;          // a live run refuses a gap within the hours
};

std::vector<Bar> inputs_of(const Case& c) {
    std::vector<Bar> out;
    const auto add = [&](int day, const Stretch& stretch) {
        for (auto time = at(day, stretch.from); time < at(day, stretch.to); time += step)
            out.push_back({base(time), base(time) + 3, base(time) - 2, base(time) + 1, 1, time});
    };
    for (const auto& stretch : c.inputs) add(0, stretch);
    add(1, {930, 1130});
    return out;
}

template <class Host>
bool played(Host& host, const Case& c, bool live) {
    const auto inputs = inputs_of(c);
    if (!live) {
        host.run(inputs.data(), static_cast<int>(inputs.size()), "30", "60");
        return true;
    }
    constexpr std::size_t known = 2;
    bool taken = host.stream_begin(inputs.data(), static_cast<int>(known), "30", "60");
    for (auto i = known; taken && i < inputs.size(); ++i) taken = host.stream_push_bar(inputs[i]);
    return taken && host.stream_end(false);
}

struct Program final : NativeStrategyHost {
    struct Fill {
        std::string label;
        double price;
        Stamp sent;
    };
    std::vector<Fill> fills;

    Program(const Case& asked, bool on_close) : c(asked) {
        NativeRunSpec spec;
        spec.identity = {"cut-bar-notice", 1};
        spec.input_tf = "30";
        spec.script_tf = "60";
        spec.tickerid = "TEST:CUT";
        spec.timezone = "UTC";
        spec.session = c.hours;
        if (c.short_monday) spec.session_corrections.emplace_back(monday, c.short_monday);
        spec.initial_capital = 100000;
        spec.point_value = 1;
        spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        spec.close_execution = on_close ? NativeCloseExecution::AfterCalculation : NativeCloseExecution::NextEligiblePoint;
        (void)configure_native(spec);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& now) override {
        if (now.script_bar_open_ms != at(0, c.before)) return;
        native_order::Request first{native_order::Transact{1.0}, "first", ""};
        first.trigger = native_order::Stop{base(at(0, c.open))};
        (void)submit(first);
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.resolved_price, fill.birth().decision_time_lower_bound});
        if (fill.request().label != "first") return;
        (void)submit(native_order::Request{native_order::Transact{1.0}, "later", ""});
        const auto at_once = submit(native_order::Request{native_order::Transact{1.0}, "at once", ""});
        if (at_once.handle) (void)execute_current(NativeCurrentExecution{*at_once.handle});
    }

private:
    const Case& c;
};

bool check_program(const Case& c, bool on_close, bool live) {
    Program program(c, on_close);
    const bool ran = played(program, c, live);
    const auto name = std::string(c.name) + ", a program" + (on_close ? " that trades on the close" : "")
        + (live ? ", live" : "");
    if (!ran || !program.last_error().empty() || program.fills.size() != 3) {
        std::printf("NOT COMPARED %s: %zu fills, expected 3, and the error '%s'\n", name.c_str(),
                    program.fills.size(), program.last_error().c_str());
        return false;
    }
    const auto opening = at(0, c.open);
    const struct {
        const char* label;
        double price;
    } want[]{{"first", base(opening)}, {"at once", base(opening)},
             {"later", on_close ? base(opening) + 1 : base(c.next)}};
    bool ok = true;
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& fill = program.fills[i];
        if (fill.label != want[i].label || fill.price != want[i].price) {
            std::printf("FAIL %s: fill %zu is '%s' at %g, expected '%s' at %g\n", name.c_str(), i + 1,
                        fill.label.c_str(), fill.price, want[i].label, want[i].price);
            ok = false;
        }
        if (i == 0 || fill.sent == opening) continue;
        std::printf("FAIL %s: '%s' was sent %lld minutes behind the opening, expected 0\n", name.c_str(),
                    fill.label.c_str(), static_cast<long long>((fill.sent - opening) / minute));
        ok = false;
    }
    return ok;
}

struct Script final : source::PineStrategyHost {
    explicit Script(const Case& asked) : c(asked) {
        source::PineStrategyConfig config;
        config.calc_on_order_fills = true;
        config.pyramiding = 2;
        config.initial_capital = 100000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session(c.hours);
        if (c.short_monday) add_session_correction(monday, c.short_monday);
    }
    void on_source_bar(const Bar& bar) override {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        if (bar.timestamp == at(0, c.before)) strategy_entry("first", true, none, base(at(0, c.open)), 1.0);
        if (bar.timestamp == at(0, c.open) && live_position_size() == 1) strategy_entry("second", true, none, none, 1.0);
    }

private:
    const Case& c;
};

// Where its two entries trade: how far above the bar's opening, and how long behind it.
using Places = std::vector<std::pair<double, Stamp>>;

Places places_of(const Script& script, const Case& c) {
    Places out;
    ReportC report{};
    script.fill_report(&report);
    for (int i = 0; i < report.trades_len; ++i)
        out.emplace_back(report.trades[i].entry_price - base(at(0, c.open)), report.trades[i].entry_time - at(0, c.open));
    BacktestEngine::free_report(&report);
    return out;
}

std::string text(const Places& places) {
    std::string out;
    for (const auto& [price, time] : places)
        out += (out.empty() ? "" : ", ") + std::to_string(price) + " after " + std::to_string(time / minute) + " minutes";
    return out.empty() ? "nothing" : out;
}

// Over all bars alone: a live run refuses a script that calculates behind its fills.
bool check_script(const Case& c, const Places& want) {
    Script script(c);
    (void)played(script, c, false);
    const auto got = places_of(script, c);
    if (script.last_error().empty() && want.size() == 2 && got == want) return true;
    std::printf("FAIL %s, a script: its entries trade at %s, expected as on a bar that nothing cuts, %s; the error is '%s'\n",
                c.name, text(got).c_str(), text(want).c_str(), script.last_error().c_str());
    return false;
}

constexpr char by_day[] = "0930-1600:23456";
const std::vector<Case> cases{
    {"a bar that nothing cuts", by_day, nullptr, {{930, 1600}}, 930, 1030, at(0, 1130)},
    {"the usual close", by_day, nullptr, {{930, 1600}}, 1430, 1530, at(1, 930)},
    {"a listed early end", by_day, "0930-1300", {{930, 1300}}, 1130, 1230, at(1, 930)},
    {"a break", "0930-1200,1230-1600:23456", nullptr, {{930, 1200}, {1230, 1600}}, 1030, 1130, at(0, 1230)},
    {"a missing input", by_day, nullptr, {{930, 1100}, {1130, 1600}}, 930, 1030, at(0, 1130), false},
};
}  // namespace

int main() {
    Script uncut(cases.front());
    (void)played(uncut, cases.front(), false);
    const auto want = places_of(uncut, cases.front());
    bool ok = true;
    for (const auto& c : cases) {
        for (const bool on_close : {false, true}) {
            ok &= check_program(c, on_close, false);
            if (c.live) ok &= check_program(c, on_close, true);
        }
        ok &= check_script(c, want);
    }
    return ok ? 0 : 1;
}
