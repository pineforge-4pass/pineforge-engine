#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A live run on hours that name no days and are split by a comma. They are open
// on Friday's evening and on Sunday's, and a market trades on one of the two.
// The other evening is no gap. A bar that is missing inside an evening is one.
// The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// UTC, days from Friday 2001-01-12.
enum Date { Thu11 = -1, Fri12, Sat13, Sun14, Mon15 };
constexpr Stamp friday = native_calendar::native_civil_days(2001, 1, 12);

constexpr Stamp at(int date, int hhmm) {
    return ((friday + date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Row {
    const char* name;
    const char* hours;
    // The first and the last bar of each piece. The first piece is history in
    // every run.
    std::vector<std::pair<Stamp, Stamp>> pieces;
    // The bar after a missing one: the run refuses it.
    Stamp refused = 0;
    const char* timeframe = "15";
};

// The later pieces are history as well, or arrive live, bar by bar.
struct Way {
    const char* name;
    bool live;
    NativeSlotLabelPolicy labels;
};

class Host final : public NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

NativeRunSpec spec_of(const Row& row, const Way& way) {
    NativeRunSpec spec;
    spec.identity = {"weekend-evening-stream", 1};
    spec.input_tf = row.timeframe;
    spec.script_tf = row.timeframe;
    spec.ticker = "EVENING";
    spec.tickerid = "TEST:EVENING";
    spec.type = "futures";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "a market with an evening beside the weekend";
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = row.hours;
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    spec.slot_label_policy = way.labels;
    return spec;
}

bool check(const Row& row, const Way& way) {
    std::vector<Bar> bars;
    std::size_t history = 0;
    for (const auto& [first, last] : row.pieces) {
        for (auto time = first; time <= last; time += 15 * minute) bars.push_back({100, 100, 100, 100, 1, time});
        if (!history || !way.live) history = bars.size();
    }
    Host host;
    const bool begun = host.configure_native(spec_of(row, way)).status == NativeSetupStatus::Applied
        && host.stream_begin(bars.data(), static_cast<int>(history), row.timeframe, row.timeframe);
    auto taken = begun ? history : 0;
    while (begun && taken < bars.size() && host.stream_push_bar(bars[taken])) ++taken;

    const bool all = taken == bars.size();
    const bool gap = host.last_error().find("in-session gap") != std::string::npos;
    // Refused history is refused as a whole: its text names the bar.
    const bool right = !row.refused ? all
        : gap && (way.live ? begun && !all && bars[taken].timestamp == row.refused : !begun);
    if (right) return true;
    std::cerr << "FAIL " << row.name << ", " << way.name << ": expected "
              << (row.refused ? "an in-session gap before " + std::to_string(row.refused) : "every bar taken")
              << "; got " << taken << " of " << bars.size() << " bars, '" << host.last_error() << "'\n";
    return false;
}

// Hours in one piece that name no days leave the weekend out, too. A market that trades on a Sunday all the
// same can hand its bars to a live run, and a declared series of days gives that date a day of its own, as in a
// run over history. Monday is still a day like the others: a bar that is missing there is a gap.
class DayHost final : public NativeStrategyHost {
public:
    std::vector<std::pair<Stamp, double>> days;  // the opening of each day, and how many bars it has

private:
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext&) override {
        days.emplace_back(bar.timestamp, bar.volume);
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

bool check_a_sunday_that_trades(NativeSlotLabelPolicy labels, bool live) {
    constexpr double whole = 26;
    std::vector<Bar> bars;
    std::vector<std::pair<Stamp, double>> want;
    for (const int date : {Fri12, Sun14, Mon15}) {
        want.emplace_back(at(date, 930), whole);
        for (auto time = at(date, 930); time < at(date, 1600); time += 15 * minute)
            bars.push_back({100, 100, 100, 100, 1, time});
    }
    const Way way{live ? "live" : "over history", live, labels};
    auto spec = spec_of({"a Sunday that trades", "0930-1600", {}}, way);
    NativeTimeframeSubscription daily;
    daily.tf = "D";
    spec.subscriptions.push_back(daily);
    DayHost host;
    bool taken = host.configure_native(spec).status == NativeSetupStatus::Applied;
    if (taken && live) {
        constexpr int friday_bars = 26;
        taken = host.stream_begin(bars.data(), friday_bars, "15", "15");
        host.days.clear();
        want.erase(want.begin());
        for (std::size_t i = friday_bars; taken && i < bars.size(); ++i) taken = host.stream_push_bar(bars[i]);
    } else if (taken) {
        host.run(bars.data(), static_cast<int>(bars.size()));
    }
    if (taken && host.last_error().empty() && host.days == want) return true;
    std::cerr << "FAIL a Sunday that trades, " << way.name << ": expected " << want.size() << " days of 26 bars; got";
    for (const auto& [opened, count] : host.days) std::cerr << ' ' << opened << " with " << count;
    std::cerr << ", '" << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    constexpr char sunday_market[] = "1900-0745,0830-1320", friday_market[] = "1500-0500,0845-1346";
    const std::pair<Stamp, Stamp> friday_by_day{at(Fri12, 830), at(Fri12, 1315)};
    const std::pair<Stamp, Stamp> friday_before_evening{at(Fri12, 845), at(Fri12, 1345)};
    const std::pair<Stamp, Stamp> monday_by_day{at(Mon15, 845), at(Mon15, 1345)};
    const std::vector<Row> rows{
        {"no bars on Friday's evening", sunday_market,
         {friday_by_day, {at(Sun14, 1900), at(Mon15, 730)}}},
        {"a bar missing on Sunday's evening", sunday_market,
         {friday_by_day, {at(Sun14, 1900), at(Sun14, 1915)}, {at(Sun14, 1945), at(Mon15, 730)}},
         at(Sun14, 1945)},
        // Friday's bar and Monday's. Each has the time of the evening that it opened on.
        {"bars of a day, none on Friday's evening", sunday_market,
         {{at(Thu11, 1900), at(Thu11, 1900)}, {at(Sun14, 1900), at(Sun14, 1900)}}, 0, "1D"},
        {"no bars on Sunday's evening", friday_market,
         {friday_before_evening, {at(Fri12, 1500), at(Sat13, 445)}, monday_by_day}},
        {"a bar missing on Friday's evening", friday_market,
         {friday_before_evening, {at(Fri12, 1500), at(Fri12, 2000)}, {at(Fri12, 2030), at(Sat13, 445)},
          monday_by_day},
         at(Fri12, 2030)},
        {"a bar missing on the Monday behind a Sunday that trades", "0930-1600",
         {{at(Fri12, 930), at(Fri12, 1545)}, {at(Sun14, 930), at(Sun14, 1545)}, {at(Mon15, 930), at(Mon15, 1000)},
          {at(Mon15, 1030), at(Mon15, 1545)}},
         at(Mon15, 1030)},
    };
    const Way ways[] = {
        {"as history", false, NativeSlotLabelPolicy::Canonical},
        {"live", true, NativeSlotLabelPolicy::Canonical},
        {"live, labels of the feed", true, NativeSlotLabelPolicy::FeedTolerant},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (const auto& way : ways) ok &= check(row, way);
    ok &= check_a_sunday_that_trades(NativeSlotLabelPolicy::Canonical, false);
    ok &= check_a_sunday_that_trades(NativeSlotLabelPolicy::Canonical, true);
    ok &= check_a_sunday_that_trades(NativeSlotLabelPolicy::FeedTolerant, true);
    return ok ? 0 : 1;
}
