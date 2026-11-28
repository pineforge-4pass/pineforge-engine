// An empty request.security timeframe with lookahead on reads the chart's own
// series when the request is fed bars finer than the chart.
//
// Target (one): what a plain request.security site with its lookahead
// argument on reads on each chart bar, when the site's timeframe is the empty
// string at run time and the host feeds requests from a 1-minute feed beside
// a 15-minute chart: that chart bar itself, exactly as the same site with the
// chart's timeframe written out.
//
// In Pine an empty request timeframe names the chart's timeframe, whatever
// the lookahead: the requested series is the chart's, one requested bar per
// chart bar, and on a chart bar the requested bar of the chart's own
// timeframe is that chart bar. The adapter's rule for the empty timeframe
// does not ask for the lookahead, so a site with lookahead on must take it
// as the same site with the chart's timeframe written out does.
//
// How often the site is evaluated is not part of that. With lookahead on the
// adapter evaluates a request on every bar of the request feed, on the
// requested bar as it stands so far, and the last feed bar of a requested bar
// carries the completed bar. A requested bar of fifteen 1-minute bars is
// evaluated fifteen times: fourteen times in progress, once completed. State
// inside the request starts over on each evaluation after a bar's first, so
// it advances once per requested bar; that is stated by its values in
// tests/test_requested_state_lookahead_on.cpp. An earlier form of this row
// asked for one evaluation per chart bar. A lookahead-off site has that; this
// one never had it, and nothing a script reads depends on it. The counts
// below are the control: which evaluations a requested bar gets, and that
// exactly one of them, the last, carries the completed bar.
//
// The run is the source host on a 15-minute chart with a 1-minute request
// feed attached and one site: request.security(syminfo.tickerid, tf,
// <expression>) with lookahead on and gaps off. Two tapes, both
// invented:
//   session  a symbol that trades 09:30 to 16:00 New York, two trading days;
//   allday   a symbol that trades all day, twelve hours across a UTC midnight.
// On each tape the site is registered twice, in two separate runs:
//   15       the chart's own timeframe written out: the control;
//   empty    the way generated code registers an input.timeframe("") left at
//            its default: the input's getter, here "".
// Both spellings name one Pine request, so both must be evaluated on the same
// bars and every chart bar must read the same bar under either.
//
// Every minute of the feed has its own open, and a chart bar is exactly its
// fifteen minutes (first open, highest high, lowest low, last close, summed
// volume), so the bar a chart bar reads says which bars it was built from.
// The expected values are the chart's own bars; nothing is read back from the
// engine to form them.
//
// Each run ends with
//   summary tape=<name> spelling=<empty|15> chart_bars=.. evaluations=..
//           per_input=.. completed_once=.. reads_own_bar=..
//           first_other_bar=.. first_other_label_offset_ms=..
// per_input counts chart bars the site was evaluated on once per bar of the
// request feed; completed_once counts chart bars with exactly one completed
// evaluation, their last; reads_own_bar counts chart bars whose body read
// that chart bar itself.

#include <pineforge/pineforge.h>
#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
#error "the lookahead-on empty-request-timeframe test drives the auxiliary security feed"
#endif

namespace {

using namespace pineforge;
namespace nc = pineforge::native_calendar;

int failures = 0;
long long checks = 0;

// `where` names the tape and the spelling, so a failing line says which run
// it is.
#define CHECK(where, condition) do {                                            \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, (where),       \
                    #condition);                                               \
    }                                                                          \
} while (0)

constexpr std::int64_t kMinuteMs = 60000;
constexpr int kMinutesPerChartBar = 15;

struct Tape {
    const char* name;
    const char* timezone;
    const char* session;
    const char* type;
    // The request feed, and the chart built from it.
    std::vector<Bar> minutes;
    std::vector<Bar> chart;
};

// Minute g of a tape opens at 1000 + 2g and closes one above it. Every value
// is a multiple of one half, so sums and comparisons are exact.
Bar minute_bar(std::size_t g, std::int64_t open_ms) {
    const double first = 1000.0 + 2.0 * static_cast<double>(g);
    return Bar{first, first + 1.5, first - 0.5, first + 1.0,
               1.0 + static_cast<double>(g % 7), open_ms};
}

// `chart_bars` consecutive 15-minute chart bars from `open_ms`, each with its
// fifteen 1-minute bars.
void append_span(Tape& tape, std::int64_t open_ms, int chart_bars) {
    for (int j = 0; j < chart_bars; ++j) {
        Bar chart{};
        for (int k = 0; k < kMinutesPerChartBar; ++k) {
            const std::int64_t minute_ms = open_ms
                + (static_cast<std::int64_t>(j) * kMinutesPerChartBar + k) * kMinuteMs;
            const Bar minute = minute_bar(tape.minutes.size(), minute_ms);
            if (k == 0) {
                chart = minute;
            } else {
                if (minute.high > chart.high) chart.high = minute.high;
                if (minute.low < chart.low) chart.low = minute.low;
                chart.close = minute.close;
                chart.volume += minute.volume;
            }
            tape.minutes.push_back(minute);
        }
        tape.chart.push_back(chart);
    }
}

bool make_tapes(std::vector<Tape>& tapes) {
    // Wednesday 2025-06-04 and Thursday 2025-06-05, 26 chart bars a day.
    Tape session{"session", "America/New_York", "0930-1600", "stock", {}, {}};
    for (int day = 4; day <= 5; ++day) {
        const auto day_start = nc::resolve_civil(session.timezone, 2025, 6, day, 9, 30);
        CHECK("tapes", day_start.has_value());
        if (!day_start) return false;
        append_span(session, day_start->epoch_ms, 26);
    }
    // 2025-06-04 18:00 UTC to 2025-06-05 06:00 UTC.
    Tape allday{"allday", "UTC", "24x7", "crypto", {}, {}};
    const auto start = nc::resolve_civil(allday.timezone, 2025, 6, 4, 18, 0);
    CHECK("tapes", start.has_value());
    if (!start) return false;
    append_span(allday, start->epoch_ms, 48);
    tapes.push_back(std::move(session));
    tapes.push_back(std::move(allday));
    return true;
}

// The one request site, lookahead on, registered the way generated code
// registers it. Every evaluation is kept with the chart bar it arrived on and
// the bar it carried, and each chart bar's body keeps the last completed
// requested bar, which is what the script reads there.
class LookaheadOnHost final : public source::PineStrategyHost {
public:
    struct Evaluation {
        long long chart_index = 0;
        bool complete = false;
        Bar bar{};
    };
    struct Read {
        bool any = false;
        Bar bar{};
    };

    explicit LookaheadOnHost(bool chart_timeframe_written)
        : written_(chart_timeframe_written) {}

    std::vector<Evaluation> evaluations;
    std::vector<Read> reads;
    long long other_sites = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (written_) {
            register_security_eval(0, "15", input_tf_, true, false);
        } else {
            // tf = input.timeframe("", "Request timeframe"), not overridden.
            register_security_eval(0, get_input_string("Request timeframe", ""), input_tf_,
                                   true, false);
        }
    }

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
        evaluation.bar = bar;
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

    bool written_;
    long long bars_seen_ = 0;
    Read latest_{};
};

bool same_bar(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
        && a.low == b.low && a.close == b.close && a.volume == b.volume;
}

// What one run recorded, kept so the two spellings can be compared.
struct Record {
    std::vector<LookaheadOnHost::Evaluation> evaluations;
    std::vector<LookaheadOnHost::Read> reads;
};

Record run_case(const Tape& tape, bool chart_timeframe_written) {
    const char* spelling = chart_timeframe_written ? "15" : "empty";
    const std::string where_text = std::string(tape.name) + ", spelling " + spelling;
    const char* where = where_text.c_str();
    const std::size_t bars = tape.chart.size();
    // Not vacuous: whole chart bars, each with its fifteen minutes.
    CHECK(where, bars >= 48);
    CHECK(where, tape.minutes.size() == bars * static_cast<std::size_t>(kMinutesPerChartBar));

    LookaheadOnHost host(chart_timeframe_written);
    host.set_syminfo_timezone(tape.timezone);
    host.set_syminfo_session(tape.session);
    host.set_syminfo_type(tape.type);
    CHECK(where, host.set_aux_security_feed(tape.minutes.data(),
                                            static_cast<int>(tape.minutes.size()), "1"));
    host.run(tape.chart.data(), static_cast<int>(bars), "15", "15");
    CHECK(where, host.last_error().empty());
    if (!host.last_error().empty()) {
        std::printf("  run failed: %s\n", host.last_error().c_str());
    }
    CHECK(where, host.other_sites == 0);
    CHECK(where, host.reads.size() == bars);

    // Evaluations per chart bar: how many, how many of them carried a
    // completed bar, and whether the last one did.
    std::vector<int> per_bar(bars, 0);
    std::vector<int> completed(bars, 0);
    std::vector<int> last_completed(bars, 0);
    for (const LookaheadOnHost::Evaluation& evaluation : host.evaluations) {
        if (evaluation.chart_index < 0
            || evaluation.chart_index >= static_cast<long long>(bars)) {
            continue;
        }
        const std::size_t i = static_cast<std::size_t>(evaluation.chart_index);
        ++per_bar[i];
        if (evaluation.complete) ++completed[i];
        last_completed[i] = evaluation.complete ? 1 : 0;
    }
    std::size_t per_input = 0;
    std::size_t completed_once = 0;
    std::size_t reads_own_bar = 0;
    long long first_other_bar = -1;
    long long first_other_label_offset_ms = 0;
    for (std::size_t i = 0; i < bars; ++i) {
        if (per_bar[i] == kMinutesPerChartBar) ++per_input;
        if (completed[i] == 1 && last_completed[i] == 1) ++completed_once;
        const bool own = i < host.reads.size() && host.reads[i].any
            && same_bar(host.reads[i].bar, tape.chart[i]);
        if (own) {
            ++reads_own_bar;
        } else if (first_other_bar < 0) {
            first_other_bar = static_cast<long long>(i);
            if (i < host.reads.size() && host.reads[i].any) {
                first_other_label_offset_ms = static_cast<long long>(
                    host.reads[i].bar.timestamp - tape.chart[i].timestamp);
            }
        }
    }
    std::printf("summary tape=%s spelling=%s chart_bars=%zu evaluations=%zu "
                "per_input=%zu completed_once=%zu reads_own_bar=%zu first_other_bar=%lld "
                "first_other_label_offset_ms=%lld\n", tape.name, spelling, bars,
                host.evaluations.size(), per_input, completed_once, reads_own_bar,
                first_other_bar, first_other_label_offset_ms);

    // The control of the counts. With lookahead on the site is evaluated on
    // every bar of the request feed, fifteen times on each chart bar, and
    // each chart bar's requested bar is completed once, by the last of them.
    CHECK(where, host.evaluations.size() == tape.minutes.size());
    CHECK(where, per_input == bars);
    CHECK(where, completed_once == bars);
    // The requested series is the chart's: every chart bar's body reads that
    // chart bar itself, by its open time and its five values.
    CHECK(where, reads_own_bar == bars);

    Record record;
    record.evaluations = host.evaluations;
    record.reads = host.reads;
    return record;
}

// Both spellings name one request: the same evaluations, in the same order,
// on the same chart bars, with the same bars, and the same bar read by every
// chart bar's body.
void compare_spellings(const Tape& tape, const Record& written, const Record& empty) {
    const std::string where_text = std::string(tape.name) + ", empty against 15";
    const char* where = where_text.c_str();
    CHECK(where, empty.evaluations.size() == written.evaluations.size());
    std::size_t same_evaluations = 0;
    for (std::size_t i = 0;
         i < empty.evaluations.size() && i < written.evaluations.size(); ++i) {
        const LookaheadOnHost::Evaluation& a = empty.evaluations[i];
        const LookaheadOnHost::Evaluation& b = written.evaluations[i];
        if (a.chart_index == b.chart_index && a.complete == b.complete
            && same_bar(a.bar, b.bar)) {
            ++same_evaluations;
        }
    }
    CHECK(where, same_evaluations == written.evaluations.size());
    CHECK(where, empty.reads.size() == written.reads.size());
    std::size_t same_reads = 0;
    for (std::size_t i = 0; i < empty.reads.size() && i < written.reads.size(); ++i) {
        const LookaheadOnHost::Read& a = empty.reads[i];
        const LookaheadOnHost::Read& b = written.reads[i];
        if (a.any == b.any && (!a.any || same_bar(a.bar, b.bar))) ++same_reads;
    }
    CHECK(where, same_reads == written.reads.size());
    std::printf("compare tape=%s evaluations_15=%zu evaluations_empty=%zu "
                "same_evaluations=%zu same_reads=%zu\n", tape.name,
                written.evaluations.size(), empty.evaluations.size(), same_evaluations,
                same_reads);
}

}  // namespace

int main() {
    std::vector<Tape> tapes;
    const bool built = make_tapes(tapes);
    CHECK("tapes", built);
    CHECK("tapes", tapes.size() == 2);
    int cases = 0;
    for (const Tape& tape : tapes) {
        // The control first: the chart's own timeframe written out.
        const Record written = run_case(tape, true);
        const Record empty = run_case(tape, false);
        compare_spellings(tape, written, empty);
        cases += 2;
    }
    std::printf("test_empty_request_timeframe_lookahead_on: %d cases, %lld checks, %d failed\n",
                cases, checks, failures);
    return failures == 0 ? 0 : 1;
}
