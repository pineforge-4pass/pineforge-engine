#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A bar of the chart that a close, a break, a listed early end or a missing input cut short. The
// input that shows that it is over comes a night, a break or a gap later. The bar is calculated
// before anybody is told of that input: "What it calculates sees nothing of input i+1"
// (docs/pages/native-engine.md). What a program collects in its input hook, the history of the
// inputs and a script's requests end there with the bar's own last input, and an order that the
// program sends at the next input trades at that input's open. A live run and one over all bars
// at once are alike. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp step = 30 * minute;  // from one input to the next
constexpr int monday = 20350205;     // the date as a run lists it

// UTC. Day 0 is that Monday.
constexpr Stamp at(int day, int hhmm) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// Each input has a price of its own, so a price tells which input it is from.
double price_at(Stamp input) { return 100.0 + static_cast<double>((input - at(0, 0)) / step); }
Stamp input_of(double price) { return at(0, 0) + std::llround(price - 100.0) * step; }

std::string text(Stamp time) {
    const auto minutes = (time - at(0, 0)) / minute;
    char out[32];
    std::snprintf(out, sizeof out, "%s %02d:%02d", minutes < 1440 ? "Monday" : "Tuesday",
                  static_cast<int>(minutes / 60 % 24), static_cast<int>(minutes % 60));
    return out;
}

struct Stretch {
    int from, to;
};
struct Cut {
    int open, last;  // where a bar of the chart opens, and its own last input
};
struct Day {
    std::vector<Stretch> inputs;
    std::vector<Cut> chart;
};

struct Case {
    const char* name;
    const char* hours;
    const char* short_monday;  // Monday's own hours, where the run lists it
    const char* chart;
    Day first, second;
    bool live = true;          // a live run refuses a gap within the hours
};

std::vector<Bar> inputs_of(const Case& c) {
    std::vector<Bar> out;
    for (int day = 0; day != 2; ++day)
        for (const auto& stretch : (day ? c.second : c.first).inputs)
            for (auto time = at(day, stretch.from); time < at(day, stretch.to); time += step) {
                const double price = price_at(time);
                out.push_back({price, price, price, price, 1, time});
            }
    return out;
}

// For each bar of the chart what its calculation has read as the last input, in two ways.
struct Read {
    Stamp chart, one, other;
};

struct Program final : NativeStrategyHost {
    static constexpr const char *one = "its input hook", *other = "the history of the inputs";
    std::vector<Read> reads;
    std::vector<double> paid;

    explicit Program(const Case& c) {
        NativeRunSpec spec;
        spec.identity = {"cut-bar", 1};
        spec.input_tf = "30";
        spec.script_tf = c.chart;
        spec.tickerid = "TEST:CUT";
        spec.timezone = "UTC";
        spec.session = c.hours;
        if (c.short_monday) spec.session_corrections.emplace_back(monday, c.short_monday);
        spec.initial_capital = 100000;
        spec.point_value = 1;
        spec.account_fx = 1;
        spec.price_tick = 0.01;
        spec.fee_kind = NativeFeeKind::CashPerExecution;
        // An order at market can trade behind the calculation of a bar.
        spec.close_execution = NativeCloseExecution::AfterCalculation;
        (void)configure_native(spec);
    }
    void on_native_run_begin() override { runtime_contexts().enable_history(); }
    void on_native_input(const Bar& input, const NativeInputContext&) override {
        heard = input.timestamp;
        if (heard == at(1, 930)) (void)submit(native_order::Request{native_order::Transact{1.0}, "at the input", ""});
    }
    void on_native_bar(const Bar&, const NativeDecisionContext& now) override {
        const auto& history = runtime_contexts();
        const auto last = history.row(history.callback_frontier() - 1);
        reads.push_back({now.script_bar_open_ms, heard, last ? last->timestamp : 0});
    }
    void on_native_applied(const native_order::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        paid.push_back(fill.resolved_price);
    }

private:
    Stamp heard = 0;
};

// What generated code builds for a request that is known only during the run.
struct Chosen final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Chosen(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// It asks for the close of the last half hour, once as every script does and once with a
// timeframe that it works out during the run.
struct Script final : source::PineStrategyHost {
    static constexpr const char *one = "a request", *other = "a request made during the run";
    std::vector<Read> reads;

    explicit Script(const Case& c) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(c.hours);
        if (c.short_monday) add_session_correction(monday, c.short_monday);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "30", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { asked = bar.close; }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({100, "30", service.active_context()}, [&] {
            return std::make_unique<Chosen>(make_runtime_security_cursor("30", false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        const double chosen = dynamic_cast<Chosen&>(service.published(handle)).value;
        reads.push_back({bar.timestamp, input_of(asked), input_of(chosen)});
    }

private:
    double asked = 0;
};

template <class Host>
bool played(Host& host, const Case& c, bool live) {
    const auto inputs = inputs_of(c);
    if (!live) {
        host.run(inputs.data(), static_cast<int>(inputs.size()), "30", c.chart);
        return true;
    }
    constexpr std::size_t known = 2;
    bool taken = host.stream_begin(inputs.data(), static_cast<int>(known), "30", c.chart);
    for (auto i = known; taken && i < inputs.size(); ++i) taken = host.stream_push_bar(inputs[i]);
    return taken && host.stream_end(false);
}

template <class Host>
bool check(const Host& host, const char* kind, const Case& c, bool live) {
    const std::string name = std::string(c.name) + ", a " + kind + (live ? ", live" : "");
    std::vector<Read> want;
    for (int day = 0; day != 2; ++day)
        for (const auto& bar : (day ? c.second : c.first).chart)
            want.push_back({at(day, bar.open), at(day, bar.last), at(day, bar.last)});
    if (!host.last_error().empty() || host.reads.size() != want.size()) {
        std::printf("NOT COMPARED %s: %zu bars of the chart, expected %zu, and the error '%s'\n", name.c_str(),
                    host.reads.size(), want.size(), host.last_error().c_str());
        return false;
    }
    bool ok = true;
    const auto same = [&](const char* what, Stamp chart, Stamp got, Stamp expected) {
        if (got == expected) return;
        std::printf("FAIL %s: at the bar of %s %s ends with %s, expected %s\n", name.c_str(), text(chart).c_str(),
                    what, text(got).c_str(), text(expected).c_str());
        ok = false;
    };
    for (std::size_t i = 0; i < want.size(); ++i) {
        const auto& got = host.reads[i];
        same("the chart", want[i].chart, got.chart, want[i].chart);
        same(Host::one, want[i].chart, got.one, want[i].one);
        same(Host::other, want[i].chart, got.other, want[i].other);
    }
    return ok;
}

bool trades_at_its_input(const Program& program, const Case& c, bool live) {
    const double want = price_at(at(1, 930));
    if (program.paid.size() == 1 && program.paid.front() == want) return true;
    std::printf("FAIL %s, a program%s: the order sent at Tuesday's first input trades %s, expected at its open %g\n",
                c.name, live ? ", live" : "",
                program.paid.empty() ? "nowhere" : ("at " + std::to_string(program.paid.front())).c_str(), want);
    return false;
}

const Day whole{{{930, 1600}},
                {{930, 1000}, {1030, 1100}, {1130, 1200}, {1230, 1300}, {1330, 1400}, {1430, 1500}, {1530, 1530}}};
const Day early{{{930, 1300}}, {{930, 1000}, {1030, 1100}, {1130, 1200}, {1230, 1230}}};
const Day with_break{{{930, 1200}, {1230, 1600}},
                     {{930, 1000}, {1030, 1100}, {1130, 1130}, {1230, 1300}, {1330, 1400}, {1430, 1500}, {1530, 1530}}};
const Day with_hole{{{930, 1000}, {1030, 1600}},
                    {{930, 930}, {1030, 1100}, {1130, 1200}, {1230, 1300}, {1330, 1400}, {1430, 1500}, {1530, 1530}}};
const Day in_one_bar{{{930, 1600}}, {{930, 1530}}};

const std::vector<Case> cases{
    {"the usual close", "0930-1600:23456", nullptr, "60", whole, whole},
    {"a listed early end", "0930-1600:23456", "0930-1300", "60", early, whole},
    {"a break", "0930-1200,1230-1600:23456", nullptr, "60", with_break, with_break},
    {"a missing input", "0930-1600:23456", nullptr, "60", with_hole, whole, false},
    {"a chart of days", "0930-1600:23456", nullptr, "1D", in_one_bar, in_one_bar},
};
}  // namespace

int main() {
    bool ok = true;
    for (const auto& c : cases)
        for (const bool live : {false, true}) {
            if (live && !c.live) continue;
            Program program(c);
            const bool ran = played(program, c, live);
            ok &= check(program, "program", c, live) && ran && trades_at_its_input(program, c, live);
            Script script(c);
            const bool went = played(script, c, live);
            ok &= check(script, "script", c, live) && went;
        }
    return ok ? 0 : 1;
}
