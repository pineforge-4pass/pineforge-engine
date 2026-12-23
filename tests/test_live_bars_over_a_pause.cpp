#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// A live run by whole bars in a market that pauses for an hour every day, which its hours
// don't name. Before the next bar the caller says that nothing traded up to it, and the run
// goes on, with the trades and the days of a run over all bars. Without the word that bar
// is refused. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

int failures = 0;
#define CHECK(condition)                                                                   \
    do {                                                                                   \
        if (!(condition)) {                                                                \
            ++failures;                                                                    \
            std::fprintf(stderr, "FAIL %s, line %d: %s\n", name, __LINE__, #condition);    \
        }                                                                                  \
    } while (0)

constexpr Stamp minute = 60'000;

// UTC. Day 0 is Monday, 2035-02-05.
constexpr Stamp at(int day, int hhmm) {
    return ((native_calendar::native_civil_days(2035, 2, 5) + day) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// A day begins at 17:00, its first bar opens at 18:00.
constexpr char whole_day[] = "1700-1700:23456";
constexpr std::size_t day_bars = 23;

Bar bar_at(Stamp time) {
    const double open = 100.0 + static_cast<double>(time / (30 * minute) % 13);
    return {open, open + 2, open - 1, open + 1, 1, time};
}

NativeRunSpec spec_of(const char* hours, const char* input, const char* chart) {
    NativeRunSpec spec;
    spec.identity = {"live-bars-over-a-pause", 1};
    spec.input_tf = input;
    spec.script_tf = chart;
    spec.tickerid = "TEST:PAUSE";
    spec.timezone = "UTC";
    spec.session = hours;
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    spec.close_execution = NativeCloseExecution::NextEligiblePoint;
    return spec;
}

// Both strategies buy on the last bar of a day, so that the trade opens behind the pause,
// and sell on the second bar of the next day. On each bar they read the last whole day.
bool buys(std::size_t bar) { return bar % day_bars == day_bars - 1; }
bool sells(std::size_t bar) { return bar % day_bars == 1 && bar > 1; }

struct Script final : source::PineStrategyHost {
    std::vector<double> reads;
    double day_close = 0;

    bool ready() {
        set_syminfo_timezone("UTC");
        set_syminfo_session(whole_day);
        return true;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) day_close = bar.close;
    }
    void on_source_bar(const Bar&) override {
        const auto bar = reads.size();
        reads.push_back(day_close);
        if (buys(bar)) strategy_entry("L", true);
        if (sells(bar)) strategy_close_all();
    }
};

// Its first live bar opens behind the first pause. With a declared series the time said
// before it makes no bars, although this run asks for bars in quiet time.
struct Program final : NativeStrategyHost {
    std::vector<double> reads;
    double day_close = 0;

    bool ready() {
        auto spec = spec_of(whole_day, "60", "60");
        spec.quiet_interval_bars = true;
        NativeTimeframeSubscription days;
        days.tf = "1D";
        spec.subscriptions.push_back(days);
        return configure_native(spec).status == NativeSetupStatus::Applied;
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        day_close = bar.close;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const auto bar = reads.size();
        reads.push_back(day_close);
        if (buys(bar)) (void)submit(native_order::Request{native_order::Transact{1.0}, "open", ""});
        if (sells(bar)) (void)submit(native_order::Request{native_order::Flatten{}, "close", ""});
    }
};

template <class Host>
void same_as_history(const char* name) {
    std::vector<Bar> bars;
    for (int day = 0; day < 3; ++day)
        for (auto time = at(day - 1, 1800); time < at(day, 1700); time += 60 * minute) bars.push_back(bar_at(time));

    Host history, live;
    CHECK(history.ready() && live.ready());
    history.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    CHECK(history.last_error().empty());
    CHECK(live.stream_begin(bars.data(), static_cast<int>(day_bars), "60", "60"));
    for (auto i = day_bars; i < bars.size(); ++i) {
        if (i % day_bars == 0) {
            // Behind the pause. The refused bar leaves the run as it was.
            CHECK(!live.stream_push_bar(bars[i]));
            CHECK(live.last_error().find("in-session gap") != std::string::npos);
            CHECK(live.stream_advance_time(bars[i].timestamp));
        }
        CHECK(live.stream_push_bar(bars[i]));
    }
    CHECK(live.stream_end(false));

    // The bar until 17:00 is the day's last one and shows its close.
    std::vector<double> reads;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto whole_days = (i + 1) / day_bars;
        reads.push_back(whole_days ? bars[whole_days * day_bars - 1].close : 0);
    }
    CHECK(history.reads == reads);
    CHECK(live.reads == reads);
    CHECK(history.trade_count() == 2);
    CHECK(live.trade_count() == 2);
    if (history.trade_count() != 2 || live.trade_count() != 2) return;
    for (int i = 0; i < 2; ++i) {
        const auto wanted = history.get_trade(i), got = live.get_trade(i);
        CHECK(wanted.entry_time == bars[static_cast<std::size_t>(i + 1) * day_bars].timestamp);
        CHECK(got.entry_time == wanted.entry_time && got.entry_price == wanted.entry_price);
        CHECK(got.exit_time == wanted.exit_time && got.exit_price == wanted.exit_price);
        CHECK(got.pnl == wanted.pnl && got.pnl != 0);
    }
}

// What the caller does behind the history, and the run's answer.
enum class Call { word, bar };
struct Step {
    Call call;
    Stamp time;
    const char* refused = nullptr;  // words of the refusal. None: the run takes it
    int calculated = -1;            // the chart's bars calculated so far, where the row looks
};

struct Row {
    const char* name;
    const char* chart;
    Stamp first, last;  // the history, by half hours
    std::vector<Step> steps;
    const char* hours = whole_day;
    bool rate_curve = false;
    int at_end = -1;          // the chart's bars calculated when the run has ended, where the row looks
    bool quiet_bars = false;  // the run asks for bars in quiet time
};

struct Counter final : NativeStrategyHost {
    int bars = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++bars; }
};

void follow(const Row& row) {
    const char* const name = row.name;
    std::vector<Bar> history;
    for (auto time = row.first; time <= row.last; time += 30 * minute) history.push_back(bar_at(time));
    Counter host;
    auto spec = spec_of(row.hours, "30", row.chart);
    spec.quiet_interval_bars = row.quiet_bars;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    if (row.rate_curve) {
        CHECK(host.configure_native_fx_curve(NativeFxCurve{{row.first}, {1.25}}).status
              == NativeSetupStatus::Applied);
    }
    CHECK(host.stream_begin(history.data(), static_cast<int>(history.size()), "30", row.chart));
    for (std::size_t i = 0; i < row.steps.size(); ++i) {
        const auto& step = row.steps[i];
        const bool taken = step.call == Call::word ? host.stream_advance_time(step.time)
                                                   : host.stream_push_bar(bar_at(step.time));
        const bool right = step.refused
            ? !taken && host.last_error().find(step.refused) != std::string::npos : taken;
        if (right && (step.calculated < 0 || host.bars == step.calculated)) continue;
        ++failures;
        std::fprintf(stderr, "FAIL %s, step %zu: expected %s%s and %d bars; got %s '%s' and %d\n", name, i + 1,
                     step.refused ? "a refusal: " : "to be taken", step.refused ? step.refused : "",
                     step.calculated, taken ? "taken" : "refused", host.last_error().c_str(), host.bars);
        return;
    }
    CHECK(host.stream_end(false));
    if (row.at_end >= 0) CHECK(host.bars == row.at_end);
}

// Hours that name no days open a Monday on Friday's evening or on Sunday's. A time said
// between the two leaves Sunday's: Monday's bar is still missing there.
void a_monday_from_its_second_evening() {
    const char* const name = "a Monday that opens on Sunday's evening";
    Counter host;
    auto spec = spec_of("1900-0745,0845-1330", "1D", "1D");
    spec.quiet_interval_bars = false;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    std::vector<Bar> history;  // from Tuesday, which opens on Monday's evening, to Friday
    for (int evening = 0; evening < 4; ++evening) history.push_back(bar_at(at(evening, 1900)));
    CHECK(host.stream_begin(history.data(), static_cast<int>(history.size()), "1D", "1D"));
    CHECK(host.stream_advance_time(at(6, 1200)));  // Sunday, the 11th
    CHECK(!host.stream_push_bar(bar_at(at(7, 1900))));
    CHECK(host.last_error().find("first missing bar opens at 2035-02-11 19:00") != std::string::npos);
    CHECK(host.stream_advance_time(at(7, 1900)));
    CHECK(host.stream_push_bar(bar_at(at(7, 1900))));
    CHECK(host.stream_end(false));
}
}  // namespace

int main() {
    same_as_history<Script>("a script");
    same_as_history<Program>("a program with a series of days");

    const auto evening = at(-1, 1800);
    const auto word = Call::word, bar = Call::bar;
    const std::vector<Row> rows{
        {"a time inside the pause", "30", evening, at(0, 1630),
         {{word, at(0, 1720)}, {bar, at(0, 1800), "first missing bar opens at 2035-02-05 17:30"}}},
        {"a time that goes back", "30", evening, at(0, 1630),
         {{word, at(0, 1800)}, {word, at(0, 1730), "regresses"}, {bar, at(0, 1800)}}},
        {"a bar before the time said", "30", evening, at(0, 1630),
         {{word, at(0, 1800)}, {bar, at(0, 1730), "out of order"}, {bar, at(0, 1800)}}},
        {"a bar missing after the next one", "30", evening, at(0, 1630),
         {{word, at(0, 1800)}, {bar, at(0, 1800)}, {bar, at(0, 1900), "first missing bar opens at 2035-02-05 18:30"}}},
        // The history has 46 bars. A rate curve gets no quiet bar either.
        {"with a rate curve", "30", evening, at(0, 1630),
         {{word, at(0, 1800), nullptr, 46}, {bar, at(0, 1800), nullptr, 47}}, whole_day, true, -1, true},
        // docs/pages/native-engine.md: "With `quiet_interval_bars` the quiet intervals up to it are
        // bars there, too, and the run then takes prints alone". Here those of 17:00 and of 17:30.
        {"quiet time makes the first live bars", "30", evening, at(0, 1630),
         {{word, at(0, 1800), nullptr, 48}, {bar, at(0, 1800), "cannot mix", 48}, {word, at(0, 1830), nullptr, 49}},
         whole_day, false, -1, true},
        // The bar of 16:30 has no trades. The word closes the chart's bar, as it does in a run by trades.
        {"a chart bar that ends in quiet time, before the first live bar", "60", evening, at(0, 1600),
         {{word, at(0, 1700), nullptr, 23}, {bar, at(0, 1700), nullptr, 23}}},
        // expectation corrected: 22 -> 23 at the word here and 0 -> 1 in the next row, because "a chart's
        // bar ends when the time that the run has been told reaches the end of its trading"
        // (docs/pages/native-engine.md, "The end of a chart's bar in a live run").
        {"a chart bar that ends in quiet time, behind a live bar", "60", evening, at(0, 1530),
         {{bar, at(0, 1600), nullptr, 22}, {word, at(0, 1700), nullptr, 23}, {bar, at(0, 1700), nullptr, 23}}},
        // A run that heard no more than the word completes its last session.
        {"the word alone, then the end", "1D", at(0, 930), at(0, 1500),
         {{word, at(0, 1530), nullptr, 0}, {word, at(0, 1600), nullptr, 1}}, "0930-1600:23456", false, 1},
    };
    for (const auto& row : rows) follow(row);
    a_monday_from_its_second_evening();
    return failures ? 1 : 0;
}
