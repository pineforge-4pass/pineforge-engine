#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

using Values = std::vector<double>;
using Pair = std::array<double, 2>;
const double missing = na<double>();
constexpr std::int64_t minute = 60000;
constexpr int close15[][4] = {{1, 2, 3, 3}, {4, 5, 6, 6}, {7, 8, 9, 9},
                              {10, 11, 12, 12}, {13, 18, 15, 15}};

std::vector<Bar> bars(int minutes, int count) {
    std::vector<Bar> out;
    const int children = 60 / minutes;
    for (int i = 0; i < count; ++i) {
        const int hour = i / children, child = i % children;
        const double open = child ? out.back().close : 2 * hour + 1;
        const double close = close15[hour][(child + 1) * (4 / children) - 1];
        out.push_back({open, std::max(open, close), std::min(open, close), close, 1,
                       minute * minutes * i});
    }
    return out;
}

bool same(double a, double b) {
    return (is_na(a) && is_na(b)) || std::abs(a - b) < 1e-12;
}

bool same(const Values& a, const Values& b) {
    return a.size() == b.size()
        && std::equal(a.begin(), a.end(), b.begin(), [](double x, double y) { return same(x, y); });
}

int failures = 0;
void row(const char* name, const std::string& error, bool ok) {
    if (!error.empty()) std::printf("ROW %s NOT COMPARED: %s\n", name, error.c_str());
    else std::printf("ROW %s %s\n", name, ok ? "PASS" : "FAIL");
    if (!ok || !error.empty()) ++failures;
}

// Generated code registers a request by one of three functions and can name this
// second base. The arguments of the script's call alone say how a request is read:
// with lookahead each period of history is calculated once, on its final bar, and
// nothing calls the base.
// expectation corrected, in every row below that counts steps: one step for each
// chart bar with the period so far, and the final bar beside it through the base ->
// one step for each period with its final bar, because docs/order-machine.md says of
// a higher timeframe "Lookahead on gives its final value throughout.", and a request
// has no second way to its chart.
using Publisher = source::PineSecurityChartPublisher;

enum class Mode { chart, once, six, seven_false, foreign };
struct Site {
    Mode mode = Mode::chart;
    bool ahead = true, gaps = false, heikinashi = false;
};
struct Step {
    Bar bar;
    source::PineRequestDelivery delivery;
    bool open, complete;
    Pair value;
};

// Literal tuple [close, f(ta.sma(close, 3))], where f(x) = x[2] - x.
// Both the SMA and the sampled argument have their own requested-bar history.
struct Helper {
    ta::SMA sma{3};
    Series<double> arg{5};
    Pair eval(const Bar& b, bool open) {
        const double x = open ? sma.compute(b.close) : sma.recompute(b.close);
        if (open) arg.push(x);
        else arg.update(x);
        return {b.close, arg[2] - x};
    }
};

struct Sample {
    Helper live;
    Pair current{missing, missing}, chart_cell{missing, missing};
    double previous = missing, chart_previous = missing;
    Values commits, chart_close, chart_diff, chart_offset;
    std::vector<Step> steps;
};

class Host : public source::PineStrategyHost, public Publisher {
public:
    explicit Host(std::vector<Site> sites = {{}}, std::string requested = "60")
        : samples(sites.size()), sites_(std::move(sites)), tf_(std::move(requested)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < static_cast<int>(sites_.size()); ++id) {
            const auto s = sites_[id];
            switch (s.mode) {
            case Mode::chart:
                register_security_chart_eval(id, tf_, input_tf_, s.ahead, s.gaps, false);
                break;
            case Mode::once:
                register_security_eval(id, tf_, input_tf_, s.ahead, s.gaps, false, true);
                break;
            case Mode::six:
                register_security_eval(id, tf_, input_tf_, s.ahead, s.gaps, s.heikinashi);
                break;
            case Mode::seven_false:
                register_security_eval(id, tf_, input_tf_, s.ahead, s.gaps, false, false);
                break;
            case Mode::foreign:
                register_security_eval(id, "TEST:OTHER", tf_, input_tf_, s.ahead, s.gaps, false);
                break;
            }
        }
    }
    void evaluate_security(int id, const Bar& b, bool complete) override {
        auto& s = samples.at(id);
        const bool open = security_series_slot_is_new(id);
        s.current = s.live.eval(b, open);
        s.chart_cell = s.current;
        s.chart_previous = s.previous; // close[1] before committing this close
        s.steps.push_back({b, current_request_delivery(id), open, complete, s.current});
        if (complete) {
            s.previous = b.close;
            s.commits.push_back(b.close);
        }
    }
    void clear_security(int id) override {
        auto& s = samples.at(id);
        s.chart_cell = {missing, missing};
        s.chart_previous = missing;
    }
    void publish_security_chart(int, const Bar&) override { ++published; }
    void on_source_bar(const Bar&) override {
        for (auto& s : samples) {
            s.chart_close.push_back(s.chart_cell[0]);
            s.chart_diff.push_back(s.chart_cell[1]);
            s.chart_offset.push_back(s.chart_previous);
        }
    }
    void feed(const std::vector<Bar>& b, int minutes) {
        run(b.data(), static_cast<int>(b.size()), std::to_string(minutes), std::to_string(minutes));
    }
    std::vector<Sample> samples;
    int published = 0;
private:
    std::vector<Site> sites_;
    std::string tf_;
};

Values closes(const Sample& s) {
    Values values;
    for (const auto& e : s.steps) values.push_back(e.bar.close);
    return values;
}

void cadence(const Sample& s, const char* name, const std::string& error) {
    bool ok = s.steps.size() == 5 && same(s.commits, {3, 6, 9, 12, 15});
    for (int hour = 0; hour < 5 && ok; ++hour) {
        const auto& e = s.steps[hour];
        ok = e.bar.timestamp == hour * 60 * minute && e.delivery.caller_valid
            && e.delivery.requested_slot == hour && e.delivery.actual_complete
            && e.delivery.publication && !e.delivery.replay
            && e.open && e.complete && e.bar.close == close15[hour][3];
    }
    row(name, error, ok);
}

void helper_rows() {
    const auto feed = bars(15, 20);
    Host host;
    host.feed(feed, 15);
    const Sample& s = host.samples[0];
    cadence(s, "hour-from-quarters", host.last_error());
    for (int minutes : {30, 60}) {
        Host other;
        other.feed(bars(minutes, 300 / minutes), minutes);
        cadence(other.samples[0], minutes == 30 ? "hour-from-halves" : "hour-on-hour",
                other.last_error());
    }

    // Fifth hour: its second child reaches 18, and it finishes at 15. SMA two
    // slots ago = (3+6+9)/3 = 6. Now it is (9+12+15)/3 = 12.
    bool whole = s.steps.size() == 5;
    if (whole) {
        const auto& e = s.steps[4];
        whole = e.bar.open == 9 && e.bar.high == 18 && e.bar.low == 9 && e.bar.close == 15
            && e.bar.volume == 4 && e.value[0] == 15 && same(e.value[1], -6);
    }
    row("tuple-final-bar", host.last_error(), whole);
    Values final, diff, offset;
    for (int i = 0; i < 20; ++i) {
        final.push_back(3 * (i / 4 + 1));
        diff.push_back(i < 16 ? missing : -6.0);
        offset.push_back(i < 4 ? missing : 3 * (i / 4));
    }
    row("tuple-chart", host.last_error(), same(s.chart_close, final)
        && same(s.chart_diff, diff));
    row("previous-close", host.last_error(), same(s.chart_offset, offset));

    // The chart ends inside the fifth hour, whose official bar closes at 24. The
    // third request has gaps, so only the hour's first chart bar reads it.
    const auto cut = bars(15, 18);
    const Bar official{9, 24, 9, 24, 10, 240 * minute};
    Host short_chart({{Mode::chart}, {Mode::six}, {Mode::six, true, true}});
    const bool installed = short_chart.set_native_security_feed("60", &official, 1);
    if (installed) short_chart.feed(cut, 15);
    const std::string error = installed ? short_chart.last_error() : "native feed refused";
    const auto snapshot = [](const Sample& sample) {
        Values v;
        for (int i = sample.live.arg.size() - 1; i >= 0; --i) v.push_back(sample.live.arg[i]);
        auto sma = sample.live.sma;
        v.push_back(sma.recompute(12)); // (9+12+12)/3
        v.push_back(sma.compute(18));   // (12+12+18)/3
        return v;
    };
    // Lookahead supplies 24 on the hour's first chart bar, so the requested average
    // is (9 + 12 + 24) / 3 = 15 and its distance from the one two hours before -9.
    Values native_close, native_diff;
    for (int i = 0; i < 18; ++i) {
        native_close.push_back(i < 16 ? 3 * (i / 4 + 1) : 24);
        native_diff.push_back(i < 16 ? missing : -9.0);
    }
    bool steps = true, reads_native = true;
    for (int id = 0; id < 3; ++id) {
        const auto& site = short_chart.samples[id];
        steps = steps && same(closes(site), {3, 6, 9, 12, 24}) && same(site.commits, {3, 6, 9, 12})
            && same(snapshot(site), {missing, missing, 6, 9, 15, 11, 14});
        for (int i = 0; i < 5 && steps; ++i) {
            const auto& e = site.steps[i];
            steps = e.delivery.caller_valid && e.delivery.requested_slot == i
                && e.bar.timestamp == i * 60 * minute && e.open && e.complete == (i < 4);
        }
        auto want = native_close, want_diff = native_diff;
        if (id == 2) {
            for (int i = 0; i < 18; ++i) if (i % 4 != 0) want[i] = want_diff[i] = missing;
        }
        reads_native = reads_native && same(site.chart_close, want) && same(site.chart_diff, want_diff);
    }
    row("native-close-of-the-last-hour", error, reads_native);
    row("one-step-for-each-hour", error, steps);

    // Recorded on TradingView: with lookahead on, a revision updates the open
    // child's close and requested average. The closed child keeps both readings.
    Host stream({{Mode::six}, {Mode::six, true, true}, {Mode::six, true, false, true}});
    const auto& sample = stream.samples[0];
    const bool started = stream.stream_begin(cut.data(), 16, "15", "15")
        && stream.stream_push_tick({cut[16].timestamp, 1, 13, 1})
        && stream.stream_advance_time(cut[17].timestamp)
        && stream.stream_push_tick({cut[17].timestamp, 2, 14, 1});
    const auto reads = [&](double price) {
        return sample.chart_close.size() == 17 && sample.chart_diff.size() == 17
            && sample.chart_close.back() == 13 && same(sample.chart_diff.back(), 6 - 34.0 / 3)
            && sample.current[0] == price && same(sample.live.arg[0], (9 + 12 + price) / 3);
    };
    const bool before = started && reads(14);
    const auto& gaps = stream.samples[1];
    const auto& synthetic = stream.samples[2];
    const bool partials = started && gaps.current[0] == 14 && synthetic.current[0] == 13.5;
    const bool revised = started && stream.stream_push_tick({cut[17].timestamp + minute, 3, 18, 1});
    const bool after = revised && reads(18) && same(sample.commits, {3, 6, 9, 12});
    // Derived from the recorded revision reading: the open child takes each revised print, so its high, low and volume are those prints' highest, lowest and sum; no separate TradingView reading of these three (probe row :8).
    const bool updated = revised && gaps.current[0] == 18 && synthetic.current[0] == 15.5;
    const bool next = revised && stream.stream_push_tick({cut[17].timestamp + 15 * minute, 4, 16, 1});
    // Derived from the recorded revision reading: the open child takes each revised print, so its high, low and volume are those prints' highest, lowest and sum; no separate TradingView reading of these three (probe row :8).
    const bool retained = next && gaps.current[0] == 16 && synthetic.current[0] == 15
        && synthetic.steps.back().bar.high == 18 && synthetic.steps.back().bar.volume == 4;
    const bool ended = next && stream.stream_end(false);
    row("lookahead-on-live-revision", ended ? "" : "live updates failed", before && after);
    row("open-request-revision", ended ? "" : "live updates failed", partials && updated && retained);
}

void completed_request_follows_later_prints() {
    const auto feed = bars(15, 5);
    Host host({{Mode::six}, {Mode::six, false}, {Mode::six, true, false, true}}, "15");
    const auto& ahead = host.samples[0].steps;
    const auto& plain = host.samples[1].steps;
    const auto& candles = host.samples[2].steps;
    const auto start = feed[4].timestamp;
    const bool traded = host.stream_begin(feed.data(), 4, "15", "15")
        && host.stream_push_tick({start, 1, 10, 1})
        && host.stream_push_tick({start + minute, 2, 12, 1});
    const bool waits = plain.size() == 4;
    const bool ended = traded && host.stream_advance_time(start + 15 * minute)
        && host.stream_end(false);
    const std::string error = ended ? "" : "live updates failed";
    const auto is = [](const Step& step, bool open, bool complete, double close) {
        return step.open == open && step.complete == complete && step.bar.close == close;
    };
    const auto whole = [](const Bar& bar) {
        return bar.open == 10 && bar.high == 12 && bar.low == 10 && bar.volume == 2;
    };
    // expectation corrected: 10 -> 12, because the requested bar is over with its last trade,
    // not with its first. The recorded revision reading above: a later print updates the open
    // child's close, and the closed child keeps its reading.
    row("completed-request-follows-prints", error, ahead.size() == 7
        && is(ahead[4], true, false, 10) && is(ahead[5], false, false, 12)
        && is(ahead[6], false, true, 12) && whole(ahead[6].bar)
        && same(host.samples[0].commits, {1, 2, 3, 3, 12})
        && host.samples[0].chart_close.back() == 12);
    // Without lookahead a request reads finished bars alone: one step, with both trades in it.
    row("finished-request-takes-all-prints", error, waits && plain.size() == 5
        && is(plain[4], true, true, 12) && whole(plain[4].bar));
    // The candles of 1, 1 to 2, 2 to 3 and 3 open and close at 1 and 1, 1 and 1.5, 1.25 and 2.5,
    // 1.875 and 3. The next one opens at (1.875 + 3) / 2 = 2.4375 and closes at 10,
    // then at (10 + 12 + 10 + 12) / 4 = 11.
    row("synthetic-request-follows-prints", error, candles.size() == 7
        && is(candles[4], true, false, 10) && is(candles[5], false, false, 11)
        && is(candles[6], false, true, 11)
        && candles[4].bar.open == 2.4375 && candles[6].bar.open == 2.4375);
}

void developing_request_folds_later_prints() {
    const auto feed = bars(15, 6);
    Host host({{Mode::six}}, "60");
    const auto start = feed[5].timestamp;
    const bool ended = host.stream_begin(feed.data(), 4, "15", "15")
        && host.stream_push_tick({feed[4].timestamp, 1, 10, 2})
        && host.stream_advance_time(start)
        && host.stream_push_tick({start, 2, 11, 3})
        && host.stream_push_tick({start + minute, 3, 15, 5})
        && host.stream_push_tick({start + 2 * minute, 4, 8, 7})
        && host.stream_push_tick({start + 3 * minute, 5, 12, 11})
        && host.stream_end(false);
    const auto& steps = host.samples[0].steps;
    row("developing-request-folds-prints", ended ? "" : "live updates failed",
        // Derived from the recorded revision reading: the open child takes each revised print, so its high, low and volume are those prints' highest, lowest and sum; no separate TradingView reading of these three (probe row :8).
        // Derived from the same rule: one callback for each print the open child takes; internal field.
        // The whole hour of the warmup takes the first of them.
        steps.size() == 6 && !steps.back().delivery.actual_complete
        && steps.back().delivery.requested_slot == steps[2].delivery.requested_slot
        && steps.back().bar.timestamp == feed[4].timestamp && steps.back().bar.open == 10
        && steps.back().bar.close == 12
        // Derived from the recorded revision reading: the open child takes each revised print, so its high, low and volume are those prints' highest, lowest and sum; no separate TradingView reading of these three (probe row :8).
        && steps.back().bar.high == 15 && steps.back().bar.low == 8
        && steps.back().bar.volume == 28);
}

void first_input_revision() {
    const auto feed = bars(15, 13);
    Host host({{Mode::six}}, "60");
    const auto start = feed[12].timestamp;
    const auto& sample = host.samples[0];
    const auto& saved = sample.live.arg;
    const bool started = host.stream_begin(feed.data(), 12, "15", "15")
        && host.stream_push_tick({start, 1, 10, 1});
    // Derived from the recorded revision reading: the open child takes each revised print, so its high, low and volume are those prints' highest, lowest and sum; no separate TradingView reading of these three (probe row :8).
    const bool first = started && saved.size() == 4 && same(saved[0], 25.0 / 3);
    const bool revised = started && host.stream_push_tick({start + minute, 2, 15, 1});
    const bool replaced = revised && sample.current[0] == 15 && saved.size() == 4
        && same(saved[0], 10) && same(saved[1], 6);
    const bool ended = revised && host.stream_end(false);
    row("first-input-revision", ended ? "" : "live updates failed", first && replaced);
}

void persistent_initializer() {
    class SeedHost final : public Host {
    public:
        SeedHost() : Host({{}}, "2") {}
        void evaluate_security(int id, const Bar& b, bool complete) override {
            const bool open = security_series_slot_is_new(id);
            if (state.size() == 0) { seed = b.close; state.push(seed); }
            else if (open) state.push(state[0]);
            else state.update(state.size() > 1 ? state[1] : seed);
            state.update(state[0] + 1);
            current = {b.close + 1, state[0], previous + 1, previous_var + 1};
            chart = current;
            real.push_back(current[1]);
            if (complete) { previous = current[2]; previous_var = current[3]; }
        }
        void on_source_bar(const Bar&) override { seen.push_back(chart); }
        Series<double> state;
        double seed = missing, previous = 0, previous_var = 0;
        Values real;
        std::array<double, 4> current{}, chart{};
        std::vector<std::array<double, 4>> seen;
    } host;
    std::vector<Bar> inputs;
    for (int i = 0; i < 4; ++i) {
        const double price = i + 1;
        inputs.push_back({price, price, price, price, 1, minute * i});
    }
    host.feed(inputs, 1);
    // A variable that keeps its value starts on the first period's own close, 2, and
    // takes one step for each of the two periods.
    row("persistent-first-period", host.last_error(), host.seed == 2 && host.state.size() == 2
        && same(host.real, {3, 4})
        && host.seen == std::vector<std::array<double, 4>>{
            {3, 3, 1, 1}, {3, 3, 1, 1}, {5, 4, 2, 2}, {5, 4, 2, 2}});
}

void controls() {
    const auto cut = bars(15, 6);
    const Values final{3, 3, 3, 3, 5, 5};
    Host mixed({{Mode::chart}, {Mode::once}, {Mode::six}, {Mode::seven_false},
                {Mode::chart, false}, {Mode::chart, true, true}, {Mode::foreign}});
    const Bar foreign[] = {{51, 51, 51, 51, 1, 0}, {65, 65, 65, 65, 1, 60 * minute}};
    const std::int64_t ends[] = {60 * minute, 120 * minute};
    const bool installed = mixed.set_symbol_feed("TEST:OTHER", "60", foreign, ends, 2);
    if (installed) mixed.feed(cut, 15);
    const std::string error = installed ? mixed.last_error() : "foreign feed refused";
    const auto& sites = mixed.samples;
    row("truncated-hour", error, same(sites[0].chart_close, final)
        && same(closes(sites[0]), {3, 5}) && same(sites[0].commits, {3})
        && mixed.published == 0);
    row("seventh-true", error, same(sites[1].chart_close, final)
        && same(closes(sites[1]), {3, 5}) && same(sites[1].commits, {3}));
    // Site 2 (six arguments) was measured on TradingView with owned scripts (2026-12-04).
    // The other functions read the same.
    row("six-and-seventh-false", error, same(sites[2].chart_close, final)
        && same(sites[3].chart_close, final) && same(closes(sites[2]), {3, 5})
        && same(closes(sites[3]), {3, 5}));
    row("lookahead-off", error, same(sites[4].chart_close, {missing, missing, missing, 3, 3, 3})
        && same(closes(sites[4]), {3}));
    // expectation corrected: each chart bar's own close -> the final close on the bar that
    // opens the hour and na on its others, because gaps only leave out the chart bars
    // that bring no new period, and that period's value is the final one.
    row("gaps-on", error, same(sites[5].chart_close, {3, missing, missing, missing, 5, missing})
        && same(closes(sites[5]), {3, 5}));
    row("foreign-symbol", error, same(sites[6].chart_close, {51, 51, 51, 51, 65, 65})
        && same(closes(sites[6]), {51, 65}));

    for (bool suppress : {false, true}) {
        Host tail;
        const auto seven = bars(15, 7); // last hour: confirmed 4,5; forming 6
        const Bar native[] = {{1, 30, 1, 30, 4, 0}, {3, 60, 3, 60, 4, 60 * minute}};
        const bool ready = tail.set_native_security_feed("60", native, 2)
            && (suppress ? tail.set_probe_suppress_tail_logic(true) : tail.set_realtime_tail(true, 7));
        if (ready) tail.feed(seven, 15);
        Values want{30, 30, 30, 30, 5, 5};
        if (!suppress) want.push_back(6);
        const auto& s = tail.samples[0];
        row(suppress ? "suppressed-tail" : "forming-tail", ready ? tail.last_error() : "tail setup failed",
            same(s.chart_close, want) && same(closes(s), {30, 5, 6})
            && same(s.commits, {30}));
    }
    Host stream;
    const bool accepted = stream.stream_begin(cut.data(), 4, "15", "15")
        && stream.stream_push_tick({cut[4].timestamp, 1, 4, 1})
        && stream.stream_advance_time(cut[5].timestamp)
        && stream.stream_push_tick({cut[5].timestamp, 2, 5, 1})
        && stream.stream_advance_time(cut[5].timestamp + 15 * minute)
        && stream.stream_end();
    // The warmup is history. Its hour is over, so the live bars open the next one.
    row("stream", accepted ? stream.last_error() : "stream call refused",
        same(closes(stream.samples[0]), {3, 4, 5}));

    Host chart, once(std::vector<Site>{{Mode::once}}), six(std::vector<Site>{{Mode::six}});
    for (Host* h : {&chart, &once, &six}) h->configure_security_evaluators();
    const auto hash = chart.broker_state_hash();
    // expectation corrected: three hashes -> one, because the three functions register
    // one request, and no state tells them apart any more.
    row("registration-hash", "", hash == once.broker_state_hash() && hash == six.broker_state_hash());
}

void sparse_periods() {
    // Only the hour's second quarter traded before a hole. The chart bar behind the
    // hole ends that hour and opens the next one: each has one step, at its own time.
    auto feed = bars(15, 6);
    feed = {feed[1], feed[4], feed[5]}; // first observation is inside the first hour
    Host host;
    host.feed(feed, 15);
    const auto& s = host.samples[0];
    std::vector<std::int64_t> stamps;
    for (const auto& e : s.steps) stamps.push_back(e.bar.timestamp);
    row("late-completion", host.last_error(), same(closes(s), {2, 5})
        && same(s.commits, {2}) && stamps == std::vector<std::int64_t>{0, 60 * minute}
        && same(s.chart_close, {2, 5, 5}) && same(s.chart_offset, {missing, 2, 2}));

    // The first 20-minute native row is missing. Its two chart bars stand in for it;
    // the following periods already have an authoritative delivery at chart open.
    const auto quarters = bars(15, 6);
    const Bar native[] = {{71, 71, 71, 71, 1, 20 * minute}, {72, 72, 72, 72, 1, 40 * minute},
                          {73, 73, 73, 73, 1, 60 * minute}};
    Host fractional({{}}, "20"), plain({{Mode::six}}, "20");
    bool ready = fractional.set_native_security_feed("20", native, 3)
        && plain.set_native_security_feed("20", native, 3);
    if (ready) {
        fractional.feed(quarters, 15);
        plain.feed(quarters, 15);
        ready = fractional.last_error().empty() && plain.last_error().empty();
    }
    const auto& f = fractional.samples[0];
    // expectation corrected: the call with six arguments read 1 on the first chart bar ->
    // 2, because lookahead on gives the period's final value throughout.
    row("fractional-native", ready ? "" : "native feed or run failed",
        same(closes(f), {2, 71, 72, 73}) && same(f.commits, {2, 71, 72, 73})
        && same(closes(plain.samples[0]), closes(f)) && same(plain.samples[0].commits, f.commits)
        && same(f.chart_close, {2, 2, 71, 72, 73, 73})
        && same(plain.samples[0].chart_close, f.chart_close));
}

void counted_calendar(const char* tf, const char* name, std::initializer_list<int> days,
                      const Values& finals) {
    std::vector<Bar> daily;
    for (int day : days) {
        const double price = static_cast<double>(daily.size() + 1);
        daily.push_back({price, price, price, price, 1, day * 1440 * minute});
    }
    Host host({{Mode::chart}, {Mode::six}}, tf);
    host.run(daily.data(), static_cast<int>(daily.size()), "D", "D");
    const auto& s = host.samples[0];
    // Derived, not measured. The opening group is absent: its days have no
    // step. The group after it stays open to the end, so nothing commits.
    row(name, host.last_error(), same(s.chart_close, finals) && same(closes(s), {finals.back()})
        && s.commits.empty() && same(host.samples[1].chart_close, finals));
}

} // namespace

int main() {
    try {
        helper_rows();
        completed_request_follows_later_prints();
        developing_request_folds_later_prints();
        first_input_revision();
        persistent_initializer();
        controls();
        sparse_periods();
        // expectation corrected: 3,3,3 and 4,4,4,4 -> na, because the
        // first fortnight and quarter began before the data start.
        // expectation corrected: na,na,na,4 -> na,4,4,4, because a request counts its
        // weeks in each year from the first Monday (recorded on TradingView for "2W").
        // 1969's is day -360, so -360 + 25 * 14 = -10 opens the group of day 3; 1970's
        // is day 4 and opens the group of days 4 to 17.
        counted_calendar("2W", "two-week-chart", {3, 4, 10, 11}, {missing, 4, 4, 4});
        counted_calendar("3M", "quarter-chart", {30, 31, 58, 89, 90},
                         {missing, missing, missing, missing, 5});
    } catch (const std::exception& e) {
        std::printf("NOT COMPARED: %s\n", e.what());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
