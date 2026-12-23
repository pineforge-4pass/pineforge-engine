#include <pineforge/native_host.hpp>

#include "../src/native_execution_consumer.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A declared series asks the calendar at the edges of a stretch. The bars between
// them join its bucket without a question: bars of one minute need no more whole
// steps than bars of five minutes of the same hours. That holds for the bars of the
// chart and for those of a finer feed, for a symbol with holidays, and where only the
// bars inside the hours count for a day. The dates and prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday
constexpr int weeks = 2;

class Host final : public NativeStrategyHost {
public:
    int completed = 0;
    double volume = 0;  // of the completed buckets

private:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        ++completed;
        volume += bar.volume;
    }
};

std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    for (int date = 0; date < weeks * 7; ++date) {
        if (date % 7 > 4) continue;
        for (int time = opens; time < closes; time += minutes)
            bars.push_back({100, 100, 100, 100, 1, monday + date * day_ms + time * minute});
    }
    return bars;
}

struct Frame {
    const char* text;
    int completed;  // in a week
};

struct Way {
    const char* name;
    bool finer_feed, holidays;
    const char* counted = "";  // the bars that count for a day, "" for each of them
};

NativeRunSpec spec_of(const Frame& frame, const Way& way, int minutes, const std::vector<Bar>& bars) {
    NativeRunSpec spec;
    spec.identity = {"series-input-work", 1};
    spec.input_tf = spec.script_tf = way.finer_feed ? "60" : std::to_string(minutes);
    spec.ticker = "MADE";
    spec.tickerid = "TEST:MADE";
    spec.type = "stock";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.timezone = "UTC";
    spec.session = "0900-1500:23456";
    spec.session_kind = way.counted;
    spec.initial_capital = 10'000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::Percent;
    spec.fee_value = 0;
    if (way.holidays) {
        spec.session_holidays.push_back(20300101);
        spec.session_holidays.push_back(20301225);
    }
    NativeTimeframeSubscription declared;
    declared.tf = frame.text;
    if (way.finer_feed) {
        declared.source = NativeSeriesSource::AuxiliaryFeed;
        spec.auxiliary_feed = NativeAuxiliaryFeed{std::to_string(minutes), bars};
    }
    spec.subscriptions.push_back(declared);
    return spec;
}

// How many bars of `minutes` took a whole step.
std::optional<std::uint64_t> whole_steps(const Frame& frame, const Way& way, int minutes) {
    const auto bars = bars_of(minutes);
    const auto chart = way.finer_feed ? bars_of(60) : bars;
    Host host;
    const auto before = NativeExecutionConsumer::debug_series_steps();
    const bool taken = host.configure_native(spec_of(frame, way, minutes, bars)).status == NativeSetupStatus::Applied;
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()));
    if (!taken || host.native_state().kind != NativeLifecycleKind::Completed
        || host.completed != weeks * frame.completed || host.volume != static_cast<double>(bars.size())) {
        std::cerr << "NOT COMPARED " << frame.text << ", " << way.name << ", bars of " << minutes
                  << ": expected a finished run with " << weeks * frame.completed << " completed and a volume of "
                  << bars.size() << ", got " << host.completed << " completed with " << host.volume << ", '"
                  << host.last_error() << "'\n";
        return std::nullopt;
    }
    return NativeExecutionConsumer::debug_series_steps() - before;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& way : {Way{"the chart's bars", false, false}, Way{"the chart's bars, holidays", false, true},
             Way{"the chart's bars in the hours", false, false, "regular"}, Way{"a finer feed", true, false},
             Way{"a finer feed, holidays", true, true},
             Way{"a finer feed in the hours, holidays", true, true, "regular"}}) {
        for (const auto& frame : {Frame{"60", 30}, Frame{"240", 10}, Frame{"D", 5}, Frame{"W", 1}}) {
            const auto five = whole_steps(frame, way, 5), one = whole_steps(frame, way, 1);
            const bool same = five && one && *one <= *five;
            if (five && one)
                (same ? std::cout : std::cerr)
                    << (same ? "" : "FAIL ") << frame.text << " from " << way.name << ": whole steps: " << *five
                    << " with bars of five minutes, " << *one << " with bars of one, expected no more\n";
            ok = ok && same;
        }
    }
    return ok ? 0 : 1;
}
