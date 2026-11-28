// A request site registered once reads, in every run, that run's own chart
// when its timeframe is the empty string.
//
// Target (one): the bars a plain request.security site with an empty
// timeframe is evaluated on, and the requested bar each chart bar's script
// body reads, in the SECOND run of a host that registered the site once,
// before its first run, and then ran twice on charts of different timeframes
// with a 1-minute request feed attached.
//
// In Pine an empty request timeframe names the chart's timeframe. Generated
// code registers its sites again at the start of every run
// (configure_security_evaluators), so each of its runs starts from the
// registered empty string. A hand-written host may register once and leave
// that hook alone. Its site must still name the chart of the run in progress,
// never the chart of an earlier run.
//
// One invented tape: a symbol that trades all day, 24 hours of 1-minute bars
// from 2025-06-04 18:00 UTC. A chart of P-minute bars is built from it, each
// bar exactly its P minutes (first open, highest high, lowest low, last
// close, summed volume). Every minute has its own open, so the bar a chart
// bar reads says which bars it was built from. The expected values are the
// chart's own bars; nothing is read back from the engine to form them.
//
// Cases:
//   control 60    a fresh host, registered once, one run on the 60-minute
//                 chart;
//   control 15    the same on the 15-minute chart;
//   15 then 60    one host, registered once: a run on the 15-minute chart,
//                 then a run on the 60-minute chart;
//   60 then 15    one host, registered once: the two runs in the other order.
// Every run checks that the site is evaluated once per chart bar, on a
// completed bar, and that every chart bar's body reads that chart bar itself.
//
// Each run ends with
//   summary case=<name> run=<first|second> chart=<15|60> chart_bars=..
//           evaluations=.. evaluated_once=.. reads_own_bar=..
//           first_other_bar=.. first_other_label_offset_ms=..
// evaluated_once counts chart bars the site was evaluated on exactly once,
// with a completed bar; reads_own_bar counts chart bars whose body read that
// chart bar itself; first_other_bar is the first chart bar that read another
// bar (-1: none) and first_other_label_offset_ms how far that bar's label
// lies after the chart bar's open.

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
#error "the two-run empty-request-timeframe test drives the auxiliary security feed"
#endif

namespace {

using namespace pineforge;

int failures = 0;
long long checks = 0;

// `where` names the case and the run, so a failing line says which run it is.
#define CHECK(where, condition) do {                                            \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, (where),       \
                    #condition);                                               \
    }                                                                          \
} while (0)

constexpr std::int64_t kMinuteMs = 60000;
// 2025-06-04 18:00 UTC: day 20243 since 1970-01-01, plus eighteen hours.
constexpr std::int64_t kTapeOpenMs = (20243LL * 86400LL + 18LL * 3600LL) * 1000LL;
constexpr int kTapeMinutes = 24 * 60;

// Minute g of the tape opens at 1000 + 2g and closes one above it. Every
// value is a multiple of one half, so sums and comparisons are exact.
Bar minute_bar(std::size_t g) {
    const double first = 1000.0 + 2.0 * static_cast<double>(g);
    return Bar{first, first + 1.5, first - 0.5, first + 1.0,
               1.0 + static_cast<double>(g % 7),
               kTapeOpenMs + static_cast<std::int64_t>(g) * kMinuteMs};
}

std::vector<Bar> make_minutes() {
    std::vector<Bar> minutes;
    minutes.reserve(static_cast<std::size_t>(kTapeMinutes));
    for (int g = 0; g < kTapeMinutes; ++g) {
        minutes.push_back(minute_bar(static_cast<std::size_t>(g)));
    }
    return minutes;
}

// The chart of `minutes_per_bar`-minute bars over the tape: each bar is
// exactly its minutes.
std::vector<Bar> chart_of(const std::vector<Bar>& minutes, int minutes_per_bar) {
    const std::size_t step = static_cast<std::size_t>(minutes_per_bar);
    std::vector<Bar> chart;
    for (std::size_t g = 0; g + step <= minutes.size(); g += step) {
        Bar bar = minutes[g];
        for (std::size_t k = 1; k < step; ++k) {
            const Bar& minute = minutes[g + k];
            if (minute.high > bar.high) bar.high = minute.high;
            if (minute.low < bar.low) bar.low = minute.low;
            bar.close = minute.close;
            bar.volume += minute.volume;
        }
        chart.push_back(bar);
    }
    return chart;
}

// A hand-written host: it registers its one request site once, before its
// first run, and does not override configure_security_evaluators(), so no run
// registers anything again. Every evaluation is kept with the chart bar it
// arrived on, and each chart bar's body keeps the last completed requested
// bar, which is what the script reads there.
class RegisteredOnceHost final : public source::PineStrategyHost {
public:
    struct Evaluation {
        long long chart_index = 0;
        bool complete = false;
    };
    struct Read {
        bool any = false;
        Bar bar{};
    };

    // request.security(syminfo.tickerid, "", <expression>), lookahead off,
    // gaps off. No run has named an input timeframe yet, so none is given.
    void register_site_once() {
        register_security_eval(0, std::string(), std::string(), false, false);
    }

    // Starts this host's own record over; the registered site is untouched.
    void begin_run() {
        evaluations.clear();
        reads.clear();
        other_sites = 0;
        bars_seen_ = 0;
        latest_ = Read{};
    }

    std::vector<Evaluation> evaluations;
    std::vector<Read> reads;
    long long other_sites = 0;

private:
    // A request's bar arrives before the body of the chart bar it belongs to:
    // bars_seen_ is that chart bar's index.
    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id != 0) {
            ++other_sites;
            return;
        }
        Evaluation evaluation;
        evaluation.chart_index = bars_seen_;
        evaluation.complete = is_complete;
        evaluations.push_back(evaluation);
        if (is_complete) {
            latest_.any = true;
            latest_.bar = bar;
        }
    }

    void clear_security(int) override {}

    void on_source_bar(const Bar&) override {
        reads.push_back(latest_);
        ++bars_seen_;
    }

    long long bars_seen_ = 0;
    Read latest_{};
};

bool same_bar(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
        && a.low == b.low && a.close == b.close && a.volume == b.volume;
}

// One run of `host` on the chart of `minutes_per_bar`-minute bars, with the
// tape attached as the 1-minute request feed.
void run_on_chart(RegisteredOnceHost& host, const std::vector<Bar>& minutes,
                  int minutes_per_bar, const char* case_name, const char* run_name) {
    const std::string timeframe = std::to_string(minutes_per_bar);
    const std::string where_text = std::string(case_name) + ", " + run_name
        + " run, chart " + timeframe;
    const char* where = where_text.c_str();
    const std::vector<Bar> chart = chart_of(minutes, minutes_per_bar);
    const std::size_t bars = chart.size();
    // Not vacuous: whole chart bars, each with all of its minutes.
    CHECK(where, bars >= 24);
    CHECK(where, minutes.size() == bars * static_cast<std::size_t>(minutes_per_bar));

    host.begin_run();
    CHECK(where, host.set_aux_security_feed(minutes.data(),
                                            static_cast<int>(minutes.size()), "1"));
    host.run(chart.data(), static_cast<int>(bars), timeframe, timeframe);
    CHECK(where, host.last_error().empty());
    if (!host.last_error().empty()) {
        std::printf("  run failed: %s\n", host.last_error().c_str());
    }
    CHECK(where, host.other_sites == 0);
    CHECK(where, host.reads.size() == bars);

    // Evaluations per chart bar, and whether every one of them was complete.
    std::vector<int> per_bar(bars, 0);
    std::vector<int> partial(bars, 0);
    for (const RegisteredOnceHost::Evaluation& evaluation : host.evaluations) {
        if (evaluation.chart_index < 0
            || evaluation.chart_index >= static_cast<long long>(bars)) {
            continue;
        }
        const std::size_t i = static_cast<std::size_t>(evaluation.chart_index);
        ++per_bar[i];
        if (!evaluation.complete) ++partial[i];
    }
    std::size_t evaluated_once = 0;
    std::size_t reads_own_bar = 0;
    long long first_other_bar = -1;
    long long first_other_label_offset_ms = 0;
    for (std::size_t i = 0; i < bars; ++i) {
        if (per_bar[i] == 1 && partial[i] == 0) ++evaluated_once;
        const bool own = i < host.reads.size() && host.reads[i].any
            && same_bar(host.reads[i].bar, chart[i]);
        if (own) {
            ++reads_own_bar;
        } else if (first_other_bar < 0) {
            first_other_bar = static_cast<long long>(i);
            if (i < host.reads.size() && host.reads[i].any) {
                first_other_label_offset_ms = static_cast<long long>(
                    host.reads[i].bar.timestamp - chart[i].timestamp);
            }
        }
    }
    std::printf("summary case=\"%s\" run=%s chart=%s chart_bars=%zu evaluations=%zu "
                "evaluated_once=%zu reads_own_bar=%zu first_other_bar=%lld "
                "first_other_label_offset_ms=%lld\n", case_name, run_name,
                timeframe.c_str(), bars, host.evaluations.size(), evaluated_once,
                reads_own_bar, first_other_bar, first_other_label_offset_ms);

    // One requested bar per chart bar of THIS run: the site is evaluated once
    // on every chart bar, with that bar completed, and never in between.
    CHECK(where, host.evaluations.size() == bars);
    CHECK(where, evaluated_once == bars);
    // The requested series is this run's chart: every chart bar's body reads
    // that chart bar itself, by its open time and its five values.
    CHECK(where, reads_own_bar == bars);
}

void set_up(RegisteredOnceHost& host) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.set_syminfo_type("crypto");
    host.register_site_once();
}

}  // namespace

int main() {
    const std::vector<Bar> minutes = make_minutes();
    int runs = 0;

    // The controls: one run per host. Each chart is sound on its own.
    {
        RegisteredOnceHost host;
        set_up(host);
        run_on_chart(host, minutes, 60, "control 60", "first");
        ++runs;
    }
    {
        RegisteredOnceHost host;
        set_up(host);
        run_on_chart(host, minutes, 15, "control 15", "first");
        ++runs;
    }
    // One host, registered once, two runs: the second run's chart is its own.
    {
        RegisteredOnceHost host;
        set_up(host);
        run_on_chart(host, minutes, 15, "15 then 60", "first");
        run_on_chart(host, minutes, 60, "15 then 60", "second");
        runs += 2;
    }
    {
        RegisteredOnceHost host;
        set_up(host);
        run_on_chart(host, minutes, 60, "60 then 15", "first");
        run_on_chart(host, minutes, 15, "60 then 15", "second");
        runs += 2;
    }
    std::printf("test_empty_request_timeframe_two_runs: %d runs, %lld checks, %d failed\n",
                runs, checks, failures);
    return failures == 0 ? 0 : 1;
}
