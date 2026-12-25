#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A date can have hours of its own. The array of a longer time frame than its
// inputs is then put together by these hours: by the usual ones the first input of
// an evening session ends as the session opens, and every element begins one input
// late. An input behind such hours or in their break ends by the usual ones: by its
// own it would end as it opens and lie in the element before. So does one before a
// late opening, or with that opening, but none behind it. The date and the prices
// are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 1'898'985'600'000;  // 6 March 2030, UTC
constexpr int hours = 2, elements = 8;

struct Row {
    const char* name;
    const char* own;  // the hours of this date
    int opens;        // the hour at which its two chart bars begin
};

constexpr Row rows[] = {
    {"an evening session", "1700-1900", 17},
    {"a bar behind an early close", "0900-1000", 9},
    {"a bar in a break", "0900-1000,1100-1200", 9},
};

// When an element opens, in minutes of the day, and how many inputs it has.
struct Element {
    int opens, inputs;
};

// Inputs of an hour, elements of two hours. The first input lies before the opening at 11:00.
// It is an element of its own there, by the usual opening at 9:30. The others are counted from
// the day's own opening (docs/pages/timeframes.md).
// expectation corrected: only the elements of two inputs -> also the one of a single input,
// because a requested bar counts however many inputs it has (docs/pages/mtf.md, "Length of the
// array"); and 11:30 and 13:30 -> 11:00 and 13:00 for those off the inputs' grid, because
// TradingView dates a bar by its place, not by its first trade (feed_reset_current in
// src/timeframe.cpp).
struct Late {
    const char* name;
    const char* own;
    int first, inputs;  // the first input in minutes of the day
    std::vector<Element> elements;
};

const Late late_rows[] = {
    {"a late opening", "1100-1300", 10 * 60, 3, {{570, 1}, {660, 2}}},
    {"a late opening off the inputs' grid", "1100-1500", 10 * 60 + 30, 5, {{570, 1}, {660, 2}, {780, 2}}},
};

class Host final : public source::PineStrategyHost {
public:
    Host(const char* usual, const char* element) : element_(element) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(usual);
    }
    std::vector<Bar> array;
    int bars = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, element_, input_tf_);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) array.push_back(bar);
    }
    void on_source_bar(const Bar&) override { ++bars; }

    const char* const element_;
};

std::vector<Bar> bars_of(int minutes, std::int64_t first, int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) bars.push_back({100, 100, 100, 100, 1, first + i * minutes * minute});
    return bars;
}

bool whole(const char* name, const Host& host, const std::vector<Element>& expected) {
    bool right = host.array.size() == expected.size();
    for (std::size_t i = 0; right && i < expected.size(); ++i)
        right = host.array[i].timestamp == midnight + expected[i].opens * minute
            && host.array[i].volume == expected[i].inputs;
    if (right) return true;
    std::cerr << "FAIL " << name << ": expected at minute";
    for (const auto& element : expected) std::cerr << ' ' << element.opens << " of " << element.inputs;
    std::cerr << " inputs, got";
    for (const auto& bar : host.array)
        std::cerr << ' ' << (bar.timestamp - midnight) / minute << " of " << bar.volume;
    std::cerr << '\n';
    return false;
}

bool holds(const Row& row) {
    const std::int64_t first = midnight + row.opens * 60 * minute;
    const auto chart = bars_of(60, first, hours), finer = bars_of(5, first, hours * 12);
    Host host("0900-1500:23456", "15");
    const bool taken = host.add_session_correction(20300306, row.own)
        && host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "5");
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.bars != hours) {
        std::cerr << "NOT COMPARED " << row.name << ": expected " << hours << " chart bars and no error, got "
                  << host.bars << ", '" << host.last_error() << "'\n";
        return false;
    }
    std::vector<Element> expected;
    for (int i = 0; i < elements; ++i) expected.push_back({row.opens * 60 + i * 15, 3});
    return whole(row.name, host, expected);
}

bool holds(const Late& row) {
    const std::int64_t first = midnight + row.first * minute;
    auto bars = bars_of(60, first, row.inputs);
    // With one of the next day the chart bar before it is over.
    bars.push_back({100, 100, 100, 100, 1, first + 24 * 60 * minute});
    Host host("0930-1600:23456", "120");
    const bool taken = host.add_session_correction(20300306, row.own);
    if (taken) host.run(bars.data(), static_cast<int>(bars.size()), "60", "240");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << row.name << ": expected a run without an error, got '" << host.last_error()
                  << "'\n";
        return false;
    }
    return whole(row.name, host, row.elements);
}

// The market closes at 12:30, and quarter hours of 12:30, 12:45, 14:45 and 15:00 still come. "A chart
// bar that opens before the close holds only elements that open before it, too" (docs/pages/mtf.md).
// So on the daily chart the array has four hours. The last one, from 12:00 on, has the two quarter
// hours behind the close that lie in it, and the later ones make no element.
bool holds_early_close() {
    auto bars = bars_of(15, midnight + 540 * minute, 16);
    // With the one of the next day the chart bar before it is over.
    for (const int at : {14 * 60 + 45, 15 * 60, 24 * 60 + 540})
        bars.push_back(bars_of(15, midnight + at * minute, 1).front());
    Host host("0900-1530:23456", "60");
    const bool taken = host.add_session_correction(20300306, "0900-1230");
    if (taken) host.run(bars.data(), static_cast<int>(bars.size()), "15", "1D");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.bars != 1) {
        std::cerr << "NOT COMPARED prints behind an early close: expected one chart bar and no error, got "
                  << host.bars << ", '" << host.last_error() << "'\n";
        return false;
    }
    return whole("prints behind an early close", host, {{540, 4}, {600, 4}, {660, 4}, {720, 4}});
}

// Four arrays: elements of two timeframes, each known before the run and made during it.
class Evening final : public source::PineStrategyHost {
public:
    using Arrays = std::array<std::vector<double>, 4>;
    std::vector<Arrays> reads;  // by chart bar

    explicit Evening(const char* usual = "0900-1500:23456", const char* one = "60", const char* two = "120")
        : timeframes{one, two} {
        set_syminfo_timezone("UTC");
        set_syminfo_session(usual);
        runtime_contexts().enable_history();
    }

private:
    const char* const timeframes[2];

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < 2; ++i) register_security_lower_tf_eval(i, timeframes[i], input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& array = now_[static_cast<std::size_t>(id)];
        if (security_lower_tf_sub_bar_index(id) == 0) array.clear();
        array.push_back(bar.close);
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)].clear(); }
    void on_source_bar(const Bar&) override {
        if (made_.empty())
            for (const char* timeframe : timeframes)
                made_.push_back(make_runtime_security_cursor(timeframe, false, false, true));
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_) {
            const auto row = runtime_contexts().row(fed_).value();
            for (std::size_t i = 0; i < made_.size(); ++i) {
                auto& array = now_[2 + i];
                made_[i].feed({row, fed_, fed_ + 1},
                              [&](const Bar& bar, bool complete) { if (complete) array.push_back(bar.close); },
                              [&] { array.clear(); });
            }
        }
        reads.push_back(now_);
    }

    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;
    Arrays now_;
};

// The arrays made during the run hold the same as those known before it.
Evening::Arrays of(const std::vector<double>& ones, const std::vector<double>& twos) {
    return Evening::Arrays{ones, twos, ones, twos};
}

bool same(const char* what, const char* way, const Evening& host, bool taken,
          const std::vector<Evening::Arrays>& want) {
    if (taken && host.last_error().empty() && host.reads == want) return true;
    std::cerr << "FAIL " << what << ", " << way << ": expected";
    const auto print = [](const std::vector<Evening::Arrays>& bars) {
        for (const auto& bar : bars) {
            std::cerr << " |";
            for (const auto& array : bar) {
                std::cerr << " {";
                for (const double close : array) std::cerr << ' ' << close;
                std::cerr << " }";
            }
        }
    };
    print(want);
    std::cerr << ", got";
    print(host.reads);
    std::cerr << ", error '" << host.last_error() << "'\n";
    return false;
}

// The usual hours end at 15:00, and no list names a date. Wednesday has one input behind that close, and
// Thursday trades only in the evening. All of these are in the arrays beside a second feed, on a chart of
// days and on one of weeks (docs/pages/mtf.md), whatever the stamp of the chart bar says. A live run takes
// no bar beside the hours that nobody has listed. So it begins behind the evening, and Friday comes live.
// Input k closes at k, so an element has the number of its last input.
// expectation corrected: Wednesday's input of 16:00 was in no array -> it is in each, because only days
// that close early are recorded without such elements. At the usual close the array of 1.16.0 stays.
// expectation corrected: on a chart that the run joins from the inputs Wednesday's late one was in its array
// -> in none, because such a chart leaves out the bars outside the hours, "and their elements too"
// (docs/pages/mtf.md). Thursday, which trades behind its hours alone, keeps its bar and its array.
bool holds_evening() {
    constexpr int day = 24 * 60, thursday = day, friday = 2 * day, monday = 5 * day;
    enum class Fed { Joined, Stamped, Dated, Live };
    struct Way {
        Fed fed;
        const char* chart;
        const char* name;
    };
    const Way ways[]{
        {Fed::Joined, "1D", "days joined from the inputs"},
        {Fed::Stamped, "1D", "days beside a second feed"},
        {Fed::Dated, "1D", "days beside a second feed, stamps that carry a date"},
        {Fed::Live, "1D", "days of a live run"},
        {Fed::Joined, "1W", "weeks joined from the inputs"},
        {Fed::Stamped, "1W", "weeks beside a second feed"},
        {Fed::Dated, "1W", "weeks beside a second feed, stamps that carry a date"},
    };
    bool ok = true;
    for (const auto& way : ways) {
        const Fed fed = way.fed;
        const bool live = fed == Fed::Live, weeks = way.chart[1] == 'W';
        std::vector<Bar> inputs;
        const auto trade = [&](int first, int count) {
            for (const Bar& bar : bars_of(60, midnight + first * minute, count)) {
                const auto close = static_cast<double>(inputs.size() + 1);
                inputs.push_back({close, close, close, close, 1, bar.timestamp});
            }
        };
        trade(9 * 60, 6);
        trade(16 * 60, 1);
        trade(thursday + 18 * 60, live ? 1 : 2);
        const std::size_t known = inputs.size();
        trade((live ? friday : monday) + 9 * 60, 6);
        std::vector<Evening::Arrays> want;
        const bool joined = live || fed == Fed::Joined;
        if (weeks) {
            want.push_back(joined ? of({1, 2, 3, 4, 5, 6, 8, 9}, {2, 4, 6, 8, 9})
                                  : of({1, 2, 3, 4, 5, 6, 7, 8, 9}, {2, 4, 6, 7, 8, 9}));
        } else {
            want.push_back(joined ? of({1, 2, 3, 4, 5, 6}, {2, 4, 6}) : of({1, 2, 3, 4, 5, 6, 7}, {2, 4, 6, 7}));
            want.push_back(live ? of({8}, {8}) : of({8, 9}, {8, 9}));
        }
        // The inputs end before the second week does: joined from them it isn't calculated.
        if (live) want.push_back(of({9, 10, 11, 12, 13, 14}, {10, 12, 14}));
        else if (!(weeks && fed == Fed::Joined)) want.push_back(of({10, 11, 12, 13, 14, 15}, {11, 13, 15}));

        Evening host;
        const int count = static_cast<int>(inputs.size());
        bool taken = true;
        if (live) {
            taken = host.stream_begin(inputs.data(), static_cast<int>(known), "60", way.chart);
            for (auto i = known; taken && i < inputs.size(); ++i) taken = host.stream_push_bar(inputs[i]);
        } else if (fed == Fed::Joined) {
            host.run(inputs.data(), count, "60", way.chart);
        } else {
            const bool dated = fed == Fed::Dated;
            const int opens = dated ? 0 : 9 * 60, evening = dated ? 0 : 18 * 60;
            const auto stamps = weeks ? std::vector<int>{monday - 7 * day + opens, monday + opens}
                                      : std::vector<int>{opens, thursday + evening, monday + opens};
            std::vector<Bar> chart;
            for (const int at : stamps) chart.push_back(bars_of(day, midnight + at * minute, 1).front());
            taken = host.set_aux_security_feed(inputs.data(), count, "60");
            if (taken) host.run(chart.data(), static_cast<int>(chart.size()), way.chart, way.chart);
        }
        ok &= same("a day that trades only in the evening", way.name, host, taken, want);
    }
    return ok;
}

// Quarter hours before the opening at 9:30 and behind the close at 16:00, and no list names a date. Their
// elements are in the array of the chart bar like all others: the hour from 15:30 on has four of 15
// minutes and two of 30 (docs/pages/mtf.md). Wednesday has inputs at 9:00, 9:15 and from 14:30 to 16:45,
// and Thursday four from 9:30 on. A daily chart bar goes on to the next opening, so beside a second feed
// Tuesday's has the first two. Input k closes at k. Without the one at 9:15 the bar of 30 minutes from
// 9:00 on is over all the same with the chart bar that holds it, and doesn't wait for the next one.
// expectation corrected: on a chart of days that the run joins from the inputs Tuesday had the first two,
// and Wednesday those behind the close -> none of them is there, because such a chart leaves out the bars
// outside the hours, "and their elements too" (docs/pages/mtf.md).
bool holds_early_and_late_trading(bool quarter_past) {
    constexpr int tuesday = 570 - 24 * 60, wednesday = 570, thursday = 570 + 24 * 60;
    const std::size_t known = quarter_past ? 14 : 13;  // a live run begins behind Thursday's second input
    std::vector<Bar> inputs;
    for (const Element& part : {Element{540, 2}, Element{870, 10}, Element{thursday, 4}})
        for (const Bar& bar : bars_of(15, midnight + part.opens * minute, part.inputs)) {
            const auto close = static_cast<double>(inputs.size() + 1);
            inputs.push_back({close, close, close, close, 1, bar.timestamp});
        }
    if (!quarter_past) inputs.erase(inputs.begin() + 1);  // the others keep their numbers
    const auto first = quarter_past ? of({1, 2}, {2}) : of({1}, {1});
    const int count = static_cast<int>(inputs.size());
    const struct {
        const char *name, *timeframe;
        std::vector<int> stamps;  // of the chart's own bars, in minutes
        std::vector<Evening::Arrays> arrays;
    } charts[]{
        {"an hour that goes on behind the close", "60", {510, 870, 930, 990, thursday},
         {first, of({3, 4, 5, 6}, {4, 6}), of({7, 8, 9, 10}, {8, 10}), of({11, 12}, {12}),
          of({13, 14, 15, 16}, {14, 16})}},
        {"a day with early and late inputs", "1D", {tuesday, wednesday, thursday},
         {first, of({3, 4, 5, 6, 7, 8, 9, 10, 11, 12}, {4, 6, 8, 10, 12}),
          of({13, 14, 15, 16}, {14, 16})}},
    };
    enum class Fed { Joined, Beside, Live };
    bool ok = true;
    for (const auto& chart : charts)
        for (const Fed fed : {Fed::Joined, Fed::Beside, Fed::Live}) {
            Evening host("0930-1600:23456", "15", "30");
            auto want = chart.arrays;
            // Thursday isn't over yet. Only a chart bar that was handed in is calculated all the same.
            if (fed != Fed::Beside && chart.stamps.size() == 3) want = {of({3, 4, 5, 6, 7, 8}, {4, 6, 8})};
            bool taken = true;
            if (fed == Fed::Joined) {
                host.run(inputs.data(), count, "15", chart.timeframe);
            } else if (fed == Fed::Beside) {
                std::vector<Bar> own;
                for (const int at : chart.stamps) own.push_back(bars_of(60, midnight + at * minute, 1).front());
                taken = host.set_aux_security_feed(inputs.data(), count, "15");
                if (taken) host.run(own.data(), static_cast<int>(own.size()), chart.timeframe, chart.timeframe);
            } else {
                taken = host.stream_begin(inputs.data(), static_cast<int>(known), "15", chart.timeframe);
                for (auto i = known; taken && i < inputs.size(); ++i) taken = host.stream_push_bar(inputs[i]);
            }
            const std::string way = fed == Fed::Joined ? "joined from the inputs"
                : fed == Fed::Beside ? "beside a second feed" : "in a live run";
            ok &= same(chart.name, (way + (quarter_past ? "" : ", no input at 9:15")).c_str(), host, taken, want);
        }
    return ok;
}

// The hours go on for a minute behind the close at 13:45. That minute belongs to the bars that end with
// the day, and they end at 13:46 (docs/pages/mtf.md, docs/pages/timeframes.md). The day's own bar closes
// at 13:45 and still has the last element: also on the last day, behind which history knows no input, on
// one whose last half hour has no trade beside a second feed, and in a live run. A day has ten inputs of
// half an hour from 08:45 on, and input k closes at k. So the third element of two hours has two. The
// last day can have hours of its own. Then these say whether it goes on, and not the usual ones.
bool holds_last_moment() {
    constexpr std::size_t a_day = 10;
    std::vector<Bar> inputs;
    for (const int opens : {8 * 60 + 45, (24 + 8) * 60 + 45})
        for (const Bar& bar : bars_of(30, midnight + opens * minute, a_day)) {
            const auto close = static_cast<double>(inputs.size() + 1);
            inputs.push_back({close, close, close, close, 1, bar.timestamp});
        }
    constexpr const char *stops = "0845-1345", *goes_on = "0845-1345E0845-1346";
    const struct {
        const char *name, *usual, *own;  // `own` are the hours of the last day, if it has some
    } markets[]{
        {"the day's last element behind the close", goes_on, nullptr},
        {"the last element of a date whose own hours stop at the close", goes_on, stops},
        {"the last element of a date whose own hours go on", stops, goes_on},
    };
    enum class Fed { Joined, Beside, Live };
    bool ok = true;
    for (const auto& market : markets)
        for (const Fed fed : {Fed::Joined, Fed::Beside, Fed::Live}) {
            auto feed = inputs;
            if (fed == Fed::Beside) feed.pop_back();
            const auto last = static_cast<double>(feed.size());
            const int count = static_cast<int>(feed.size());
            Evening host(market.usual);
            bool taken = !market.own || host.add_session_correction(20300307, market.own);
            if (fed == Fed::Live) {
                taken = taken && host.stream_begin(feed.data(), static_cast<int>(a_day), "30", "1D");
                for (auto i = a_day; taken && i < feed.size(); ++i) taken = host.stream_push_bar(feed[i]);
            } else if (fed == Fed::Joined) {
                host.run(feed.data(), count, "30", "1D");
            } else {
                const std::vector<Bar> chart{inputs[0], inputs[a_day]};
                taken = taken && host.set_aux_security_feed(feed.data(), count, "30");
                if (taken) host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
            }
            ok &= same(market.name,
                       fed == Fed::Joined ? "days joined from the inputs"
                           : fed == Fed::Beside ? "days beside a second feed that lacks the last input"
                                                : "days of a live run",
                       host, taken,
                       {of({2, 4, 6, 8, 10}, {4, 8, 10}), of({12, 14, 16, 18, last}, {14, 18, last})});
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok = holds(row) && ok;
    for (const auto& row : late_rows) ok = holds(row) && ok;
    ok = holds_early_close() && ok;
    ok = holds_evening() && ok;
    ok = holds_early_and_late_trading(true) && ok;
    ok = holds_early_and_late_trading(false) && ok;
    ok = holds_last_moment() && ok;
    return ok ? 0 : 1;
}
