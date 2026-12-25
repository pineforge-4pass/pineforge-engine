#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart with the regular hours can have early and late bars all the same, or bars on a day
// that neither the hours nor the list of trading days name. Such a bar lasts as long as its
// timeframe says, but not beyond the next opening of the hours: an hourly bar of 9:00 ends at
// 9:30. A request reads there what has closed by then, as on any other chart bar and however
// the bars came in. In front of a break that the hours count, a bar keeps its full length, too,
// and reads what closes in the break up to its end. The hours, the dates and the prices are
// made up.

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 1'893'542'400'000;  // Wednesday, 2 January 2030, UTC

// From one time of Wednesday to another: 930 is 9:30, and 8130 is 9:30 three days later.
struct Stretch {
    int from, to;
};

// The chart bars of 15 minutes and those of an hour. Both charts have no bar in between.
const std::vector<Stretch> quarters{{900, 1000}, {1530, 1630}};
const std::vector<Stretch> hours{{800, 900}, {900, 930}, {930, 1030}, {1530, 1600}, {1600, 1700}};
// Friday from 13:30 to 16:00 and Saturday from 9:30 to 12:30. The list of trading days holds
// the Friday alone.
const std::vector<Stretch> weekend{{6130, 6400}, {8130, 8430}};
constexpr std::int64_t friday = midnight + 48 * 60 * minute;
// A day with a break. The hourly bar of 11:30 trades until 12:00 and ends at 12:30.
const std::vector<Stretch> paused{{930, 1200}, {1330, 1600}};
// A Friday, and a Saturday that nobody names, on hours that pause from 12:00 to 12:15. A comma parts them, so the
// hourly bar of 11:30 ends at 12:00 with its last trade, on the Friday as on the Saturday: that is "a day like the
// others" (docs/pages/mtf.md), and "`time_close` is the end of the bar's last trading, on the chart and in a
// request alike".
const std::vector<Stretch> saturday{{5730, 6000}, {6015, 6400}, {8130, 8400}, {8415, 8715}};
const std::vector<Stretch> around_saturday{{5600, 6600}, {8000, 9000}};
// Friday's last bar, and a Saturday that trades with the usual break and is told by hours of its own.
const std::vector<Stretch> told_saturday{{6330, 6400}, {8130, 8400}, {8530, 8800}};
// Wednesday is a short day, and its last hourly bar ends with it. Then the first one of Thursday. The date's own
// hours say it, or the list of all trading days. Another symbol trades on, and TradingView shows nothing of that:
// recorded on the hourly bar of 12:30 of a day until 13:00, a value of "15" is the one that
// closes at 13:00, and arrays of "5" and "15" have six and two elements.
const std::vector<Stretch> shortened{{930, 1300}, {3330, 3430}};
const auto listed_short = shortened;
// By the list Wednesday trades in the evening alone, and that ends inside of an hour.
const std::vector<Stretch> evening{{1630, 1715}, {3330, 3430}};
// The list has Wednesday and Thursday as one day, as where Wednesday is off and trades for Thursday. Wednesday ends
// by its usual hours all the same, and Thursday closes early. A bar of four hours ends with each of the two.
const std::vector<Stretch> joined_dates{{930, 1600}, {3330, 3700}};
const std::vector<Stretch> around_joined_dates{{800, 1800}, {3200, 4200}};
// The bars that an exchange gives itself, and those of another symbol, begin before the
// chart, trade in its breaks and go on behind it.
const std::vector<Stretch> traded{{800, 1800}};
// Hourly bars of a day without a trade from 14:30 to the close at 16:00. Late ones follow, and the
// first ones of Thursday. The exchange's own bars of that day are those of its hours.
const std::vector<Stretch> thin{{930, 1430}, {1630, 1830}, {3330, 3630}};
const std::vector<Stretch> by_hours{{930, 1600}, {3330, 4000}};

// Bars of so many minutes. The price of each is the time of day at which it closes, so the
// value that a chart bar reads tells up to when it reads.
std::vector<Bar> bars_of(int width, const std::vector<Stretch>& stretches) {
    const auto minutes = [](int clock) { return clock / 100 * 60 + clock % 100; };
    std::vector<Bar> out;
    for (const auto& stretch : stretches) {
        const int end = minutes(stretch.to);
        for (int open = minutes(stretch.from); open < end; open += width) {
            const int close = std::min(open + width, end);
            const double price = close / 60 * 100 + close % 60;
            out.push_back({price, price, price, price, 1, midnight + open * minute});
        }
    }
    return out;
}

std::string text(const Bar& bar) { return std::to_string(static_cast<int>(bar.close)); }
int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

enum class Ask {
    Official,    // bars of the exchange itself
    Array,       // request.security_lower_tf
    OtherValue,  // another symbol
    OtherArray,  // an array of another symbol
    Chosen,      // known only during the run, as when a script works its timeframe out
    Inside,      // the same in the expression of another request
};

enum class Way {
    Chart,   // the chart's own bars
    Joined,  // bars of five minutes, from which the engine makes the chart's
    Beside,  // bars of five minutes beside the chart's
    Live,    // the chart's own bars, the last ones one after the other
};

struct Row {
    const char* name;
    Ask ask;
    const char *timeframe, *chart;
    const std::vector<Stretch>& bars;  // of the chart
    std::vector<Way> ways;
    std::vector<std::string> reads;  // of each chart bar, the elements of an array one by one
    const char* session = "0930-1600:23456";
    bool extended = true;  // the chart has early and late bars
};

// What generated code builds for a request that is known only during the run.
struct Chosen final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value;

    explicit Chosen(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = text(bar); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    const Row& row;
    const bool array;
    std::string now;
    std::vector<std::string> reads;

    explicit Host(const Row& asked)
        : row(asked), array(asked.ask == Ask::Array || asked.ask == Ask::OtherArray) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(row.session);
        if (row.ask == Ask::Chosen || row.ask == Ask::Inside) runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        switch (row.ask) {
            case Ask::Official: register_security_eval(0, row.timeframe, input_tf_, false, false); break;
            case Ask::Array: register_security_lower_tf_eval(0, row.timeframe, input_tf_); break;
            case Ask::OtherValue:
                register_security_eval(0, "TEST:B", row.timeframe, input_tf_, false, false, false);
                break;
            case Ask::OtherArray:
                register_security_lower_tf_eval(0, "TEST:B", row.timeframe, input_tf_);
                break;
            case Ask::Inside: register_security_eval(0, row.chart, input_tf_, false, false); break;
            case Ask::Chosen: break;
        }
    }
    std::string choose() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({100, row.timeframe, service.active_context()}, [&] {
            return std::make_unique<Chosen>(make_runtime_security_cursor(row.timeframe, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Chosen&>(service.published(handle)).value;
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (row.ask == Ask::Inside) now = choose();
        else if (!array) now = text(bar);
        else if (complete) now += (now.empty() ? "" : " ") + text(bar);
    }
    void on_source_bar(const Bar&) override {
        if (row.ask == Ask::Chosen) now = choose();
        reads.push_back(now);
        if (array) now.clear();
    }
};

bool hand_in(Host& host, const Row& row) {
    if (!host.set_syminfo_string("tickerid", "TEST:A")) return false;
    if (row.extended && (!host.set_syminfo_string("session_kind", "extended")
                         || !host.set_syminfo_string("extended_hours", "0400-2000"))) return false;
    if (&row.bars == &weekend
        && !host.set_symbol_calendar({{friday + 570 * minute, friday + 960 * minute}})) return false;
    if (&row.bars == &shortened && !host.add_session_correction(20300102, "0930-1300")) return false;
    if (&row.bars == &told_saturday && !host.add_session_correction(20300105, "0930-1200U1330-1600")) return false;
    const auto listed = [&](int opens, int closes) {
        return host.set_symbol_calendar({{midnight + opens * minute, midnight + closes * minute},
                                         {midnight + 2010 * minute, midnight + 2400 * minute}});
    };
    if (&row.bars == &listed_short && !listed(570, 780)) return false;
    if (&row.bars == &evening && !listed(990, 1035)) return false;
    if (&row.bars == &joined_dates
        && !host.set_symbol_calendar({{midnight + 570 * minute, midnight + 2220 * minute}})) return false;
    const int width = std::stoi(row.timeframe);
    const auto bars = bars_of(width, &row.bars == &thin ? by_hours
        : &row.bars == &saturday || &row.bars == &told_saturday ? around_saturday
        : &row.bars == &joined_dates ? around_joined_dates : traded);
    if (row.ask == Ask::Official) return host.set_native_security_feed(row.timeframe, bars.data(), count(bars));
    if (row.ask != Ask::OtherValue && row.ask != Ask::OtherArray) return true;
    std::vector<std::int64_t> closes;
    for (const Bar& bar : bars) closes.push_back(bar.timestamp + width * minute);
    return host.set_symbol_feed("TEST:B", row.timeframe, bars.data(), closes.data(), count(bars));
}

bool play(Host& host, const Row& row, Way way) {
    const auto chart = bars_of(std::stoi(row.chart), row.bars);
    const auto fives = bars_of(5, row.bars);
    if (way == Way::Beside && !host.set_aux_security_feed(fives.data(), count(fives), "5")) return false;
    if (way == Way::Joined) {
        host.run(fives.data(), count(fives), "5", row.chart);
        return true;
    }
    if (way != Way::Live) {
        host.run(chart.data(), count(chart), row.chart, row.chart);
        return true;
    }
    // A live run takes no gap within the hours, so it begins behind that one.
    constexpr std::size_t known = 5;
    bool taken = host.stream_begin(chart.data(), static_cast<int>(known), row.chart, row.chart);
    for (auto i = known; taken && i < chart.size(); ++i) taken = host.stream_push_bar(chart[i]);
    return taken && host.stream_end();
}

bool check(const Row& row, Way way) {
    Host host(row);
    const bool played = hand_in(host, row) && play(host, row, way);
    if (played && host.last_error().empty() && host.reads == row.reads) return true;
    std::cerr << "FAIL " << row.name << ", way " << static_cast<int>(way) << ": expected";
    for (const auto& value : row.reads) std::cerr << " [" << value << ']';
    std::cerr << ", got";
    for (const auto& value : host.reads) std::cerr << " [" << value << ']';
    std::cerr << ", error '" << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    // The time at which each chart bar ends.
    const std::vector<std::string> quarter_ends{"915", "930", "945", "1000", "1545", "1600", "1615", "1630"};
    const std::vector<std::string> hour_ends{"900", "930", "1030", "1600", "1700"};
    const std::vector<std::string> paused_ends{"1030", "1130", "1230", "1430", "1530", "1600"};
    // What another symbol trades behind the short day comes in no chart bar.
    const std::vector<std::string> short_arrays{"945 1000 1015 1030", "1045 1100 1115 1130", "1145 1200 1215 1230",
                                                "1245 1300", ""};
    constexpr const char* breaks = "0930-1200U1330-1600:23456";

    const std::vector<Row> rows{
        {"official bars of 5 minutes", Ask::Official, "5", "15", quarters, {Way::Chart}, quarter_ends},
        // A bar that goes on behind the end of the chart bar belongs to the next one.
        {"official bars of 10 minutes", Ask::Official, "10", "15", quarters, {Way::Chart},
         {"910", "930", "940", "1000", "1540", "1600", "1610", "1630"}},
        {"official half hours", Ask::Official, "30", "60", hours, {Way::Chart}, hour_ends},
        // Longer than the chart's bars and no multiple of them. The last one closes at 16:00, and the
        // first late bar shows it. A live run stops before that bar: it misses the ones without a trade.
        {"official bars of 90 minutes", Ask::Official, "90", "60", thin, {Way::Chart, Way::Joined},
         {"", "1100", "1230", "1230", "1400", "1600", "1600", "1600", "3500", "3630"},
         "0930-1600:23456", false},
        {"another symbol", Ask::OtherValue, "15", "60", hours, {Way::Chart}, hour_ends},
        {"an array of another symbol", Ask::OtherArray, "5", "15", quarters, {Way::Chart, Way::Joined},
         {"905 910 915", "920 925 930", "935 940 945", "950 955 1000", "1535 1540 1545", "1550 1555 1600",
          "1605 1610 1615", "1620 1625 1630"}},
        {"an array", Ask::Array, "10", "15", quarters, {Way::Joined, Way::Beside},
         {"910", "920 930", "940", "950 1000", "1540", "1550 1600", "1610", "1620 1630"}},
        {"chosen during the run", Ask::Chosen, "15", "15", quarters,
         {Way::Chart, Way::Joined, Way::Live}, quarter_ends},
        {"chosen during the run, a day off the list", Ask::Chosen, "60", "60", weekend,
         {Way::Chart, Way::Joined, Way::Live}, {"6230", "6330", "6400", "8230", "8330", "8430"}},
        {"inside another request", Ask::Inside, "15", "15", quarters, {Way::Chart}, quarter_ends},
        {"official quarters over a break", Ask::Official, "15", "60", paused, {Way::Chart},
         paused_ends, breaks, false},
        {"another symbol over a break", Ask::OtherValue, "15", "60", paused, {Way::Chart, Way::Joined},
         paused_ends, breaks, false},
        // expectation corrected: 8415 -> 8400, because the bar of 11:30 ends with its last trade there, as on the
        // Friday before it. It showed the other symbol's bar of the break, which closes behind that.
        {"another symbol over a break on a day that nobody names", Ask::OtherValue, "15", "60", saturday,
         {Way::Chart, Way::Joined},
         {"5830", "5930", "6000", "6115", "6215", "6315", "6400", "8230", "8330", "8400", "8515", "8615", "8715"},
         "0930-1200,1215-1600:23456", false},
        // The bar of 11:30 ends at 12:30 on a Saturday, too, and has four quarters.
        {"an array of another symbol over a break on a Saturday with hours of its own", Ask::OtherArray, "15", "60",
         told_saturday, {Way::Chart, Way::Joined},
         {"6345 6400", "8145 8200 8215 8230", "8245 8300 8315 8330", "8345 8400 8415 8430", "8545 8600 8615 8630",
          "8645 8700 8715 8730", "8745 8800"}, breaks, false},
        // On Thursday the last bar of Wednesday is still the last one.
        {"another symbol on a date with hours of its own", Ask::OtherValue, "15", "60", shortened,
         {Way::Chart, Way::Joined}, {"1030", "1130", "1230", "1300", "1800"}},
        {"another symbol on a short day of the list", Ask::OtherValue, "15", "60", listed_short,
         {Way::Chart, Way::Joined}, {"1030", "1130", "1230", "1300", "1800"}},
        {"an array of another symbol on a date with hours of its own", Ask::OtherArray, "15", "60", shortened,
         {Way::Chart, Way::Joined}, short_arrays},
        {"an array of another symbol on a short day of the list", Ask::OtherArray, "15", "60", listed_short,
         {Way::Chart, Way::Joined}, short_arrays},
        {"another symbol on an evening alone, by the list", Ask::OtherValue, "15", "60", evening,
         {Way::Chart, Way::Joined}, {"1715", "1800"}, "0930-1600:23456", false},
        {"another symbol on two dates that the list has as one day", Ask::OtherValue, "15", "240", joined_dates,
         {Way::Chart, Way::Joined}, {"1330", "1600", "3700"}, "0930-1600:23456", false},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (const auto way : row.ways) ok &= check(row, way);
    return ok ? 0 : 1;
}
