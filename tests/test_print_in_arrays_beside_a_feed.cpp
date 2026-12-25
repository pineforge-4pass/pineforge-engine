#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Some feeds have one more row that opens exactly at the close of a day, the print of the closing price.
// An array of request.security_lower_tf has no element for it: "only a closing print, a single bar at the
// close itself, makes none of its own" (docs/pages/mtf.md). As recorded on TradingView, the array of a
// day from 9:30 to 16:00 has seven hours, the last one from 15:30 on, and that of a day which closed at
// 13:00 has none from there on (test_request_ways_agree.cpp). An element that is put together from
// shorter rows, and whose own time goes on over the close, has the print as its last row.
//
// The array is the same "whichever way the finer bars come in". The run joins its chart from the rows, or
// they are a feed beside the chart's own bars, stamped with their opening or with their date alone, or
// the finer one of two such feeds. The array is written in the script, or the script makes it while it
// runs. The feed has announced its prints or not. One date closes early, as hours of its own say. The
// dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Array = std::vector<Bar>;

constexpr Stamp minute = 60'000;
constexpr Stamp wednesday = native_calendar::native_civil_days(2030, 3, 6);
constexpr Stamp at(int day, int time) { return ((wednesday + day) * 1440 + time) * minute; }

// The hours are 0900-1500. Thursday closes at 12:30. The last date is the Monday of the next week.
constexpr int opens = 540;
struct Date {
    int day, closes;
};
constexpr Date dates[]{{0, 900}, {1, 750}, {2, 900}, {5, 900}};

struct Row {
    int day, time;
    bool print;
    Bar bar;
};
std::vector<Row> rows_of(int width, bool prints) {
    std::vector<Row> rows;
    const auto add = [&](int day, int time, bool print) {
        const auto before = static_cast<double>(rows.size());
        const double price = 100 + 10 * before;
        rows.push_back({day, time, print, {price, price + 3, price - 2, price + 1, before + 1, at(day, time)}});
    };
    for (const Date& date : dates) {
        for (int time = opens; time < date.closes; time += width) add(date.day, time, false);
        if (prints) add(date.day, date.closes, true);
    }
    return rows;
}
std::vector<Bar> bars_of(const std::vector<Row>& rows) {
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    return bars;
}
int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

// A bar without volume has no row yet. It keeps its stamp.
void take(Bar& whole, const Bar& row) {
    const auto stamp = whole.timestamp;
    if (whole.volume == 0) {
        whole = row;
    } else {
        whole.high = std::max(whole.high, row.high);
        whole.low = std::min(whole.low, row.low);
        whole.close = row.close;
        whole.volume += row.volume;
    }
    whole.timestamp = stamp;
}

// The chart bar that holds a time, as a number that grows.
int chart_bar(const std::string& chart, int day, int time) {
    return chart == "240" ? day * 10 + (time - opens) / 240 : chart == "1D" ? day : (day + 2) / 7;
}

std::vector<Bar> chart_over(const std::vector<Row>& rows, const std::string& chart, bool dated) {
    std::vector<Bar> bars;
    int before = -1;
    for (const Row& row : rows) {
        const int bar = chart_bar(chart, row.day, row.time);
        if (bar != before) {
            const int day = chart == "1W" ? row.day - (row.day + 2) % 7 : row.day;
            bars.push_back({0, 0, 0, 0, 0, at(day, dated ? 0 : chart == "240" ? row.time : opens)});
        }
        before = bar;
        take(bars.back(), row.bar);
    }
    return bars;
}

// The elements of `length` minutes, by chart bar.
std::vector<Array> arrays_of(const std::vector<Row>& rows, int width, const std::string& chart, int length) {
    std::vector<Array> arrays;
    int before = -1;
    for (const Date& date : dates)
        for (int from = opens; from < date.closes; from += length) {
            const int bar = chart_bar(chart, date.day, from);
            if (bar != before) arrays.emplace_back();
            before = bar;
            Bar element{0, 0, 0, 0, 0, at(date.day, from)};
            for (const Row& row : rows)
                if (row.day == date.day && from <= row.time && row.time < from + length
                    && (!row.print || length > width)) take(element, row.bar);
            arrays.back().push_back(element);
        }
    return arrays;
}

class Host final : public source::PineStrategyHost {
public:
    // By chart bar: the arrays that are written in the script, and behind them those made while it runs.
    std::vector<std::vector<Array>> reads;

    Host(std::vector<std::string> elements, bool makes)
        : elements_(std::move(elements)), makes_(makes), now_(elements_.size() * (makes ? 2 : 1)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
        if (makes) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < elements_.size(); ++i)
            register_security_lower_tf_eval(static_cast<int>(i), elements_[i], input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& array = now_[static_cast<std::size_t>(id)];
        if (security_lower_tf_sub_bar_index(id) == 0) array.clear();
        array.push_back(bar);
    }
    void clear_security(int id) override { now_[static_cast<std::size_t>(id)].clear(); }
    void on_source_bar(const Bar&) override {
        if (makes_) make();
        reads.push_back(now_);
    }
    void make() {
        if (cursors_.empty())
            for (const auto& element : elements_)
                cursors_.push_back(make_runtime_security_cursor(element, false, false, true));
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_) {
            const auto row = runtime_contexts().row(fed_).value();
            for (std::size_t i = 0; i < cursors_.size(); ++i) {
                auto& array = now_[elements_.size() + i];
                cursors_[i].feed({row, fed_, fed_ + 1},
                                 [&](const Bar& bar, bool complete) { if (complete) array.push_back(bar); },
                                 [&] { array.clear(); });
            }
        }
    }

    const std::vector<std::string> elements_;
    const bool makes_;
    std::vector<Array> now_;
    std::vector<source::PineRuntimeSecurityCursor> cursors_;
    std::uint64_t fed_ = 0;
};

bool same(const Array& a, const Array& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Bar& one, const Bar& other) {
        return one.open == other.open && one.high == other.high && one.low == other.low && one.close == other.close
            && one.volume == other.volume && one.timestamp == other.timestamp;
    });
}

std::string text(const Array& array) {
    std::string out = std::to_string(array.size()) + " elements";
    for (const Bar& bar : array) {
        const auto time = bar.timestamp / minute % 1440;
        out += ", " + std::to_string(time / 60) + ':' + std::to_string(time % 60);
        for (const double value : {bar.open, bar.high, bar.low, bar.close, bar.volume})
            out += ' ' + std::to_string(static_cast<long>(value));
    }
    return out;
}

enum class Way { Joined, Beside, Dated, TwoFeeds };
constexpr const char* ways[]{"joined from the rows", "with a feed beside it",
                             "with a feed beside it, stamped with dates",
                             "with two feeds beside it, of which the finer one has the prints"};

bool check(const std::string& chart, const std::vector<int>& lengths, int width, Way way, bool announced) {
    const bool two = way == Way::TwoFeeds;
    const auto rows = rows_of(width, true);
    std::vector<std::string> elements;
    std::vector<std::vector<Array>> want;
    for (const int length : lengths) {
        if (length % width) continue;
        elements.push_back(std::to_string(length));
        want.push_back(arrays_of(rows, width, chart, length));
        // The rows end before their second week does. A chart that is joined from them doesn't show it yet.
        if (way == Way::Joined && chart == "1W") want.back().pop_back();
    }
    const auto feed = bars_of(rows), hours = bars_of(rows_of(60, false));
    const auto input = std::to_string(width);
    const auto name = "a chart of " + chart + ' ' + ways[static_cast<int>(way)] + ", rows of " + input + " minutes"
        + (announced ? ", prints announced" : "");
    Host host(elements, !two);
    if (announced) host.set_syminfo_metadata("closing_prints", 1);
    bool taken = host.add_session_correction(20300307, "0900-1230");
    if (way == Way::Joined) {
        if (taken) host.run(feed.data(), count(feed), input, chart);
    } else {
        const auto own = chart_over(rows, chart, way == Way::Dated);
        if (two)
            taken = taken && host.set_aux_security_feed(hours.data(), count(hours), "60")
                && host.set_aux_security_finer_feed(feed.data(), count(feed), input);
        else
            taken = taken && host.set_aux_security_feed(feed.data(), count(feed), input);
        if (taken) host.run(own.data(), count(own), chart, chart);
    }
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty()
        || host.reads.size() != want.front().size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << want.front().size()
                  << " chart bars and no error, got " << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < host.reads.size(); ++bar)
        for (std::size_t i = 0; i < host.reads[bar].size(); ++i) {
            const bool made = i >= elements.size();
            const auto element = made ? i - elements.size() : i;
            const auto& got = host.reads[bar][i];
            if (same(got, want[element][bar])) continue;
            ok = false;
            std::cerr << "FAIL " << name << ", elements of " << elements[element]
                      << (made ? ", made during the run" : "") << ", chart bar " << bar << ": expected "
                      << text(want[element][bar]) << "; got " << text(got) << '\n';
        }
    return ok;
}
}  // namespace

int main() {
    const struct {
        const char* timeframe;
        std::vector<int> lengths;
        std::vector<Way> ways;
    } charts[]{
        {"240", {15, 60, 120}, {Way::Joined, Way::Beside}},
        {"1D", {15, 45, 60, 240}, {Way::Joined, Way::Beside, Way::Dated}},
        {"1W", {15, 60, 240}, {Way::Joined, Way::Beside, Way::Dated}},
    };
    bool ok = true;
    for (const bool announced : {false, true}) {
        for (const auto& chart : charts)
            for (const Way way : chart.ways)
                for (const int width : {15, 60}) ok &= check(chart.timeframe, chart.lengths, width, way, announced);
        ok &= check("1D", {15, 30, 45}, 15, Way::TwoFeeds, announced);
    }
    return ok ? 0 : 1;
}
