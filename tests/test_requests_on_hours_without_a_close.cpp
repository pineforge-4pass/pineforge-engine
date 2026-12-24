#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// "With hours such as 1700-1700 a day ends where the next one opens, and there every requested bar
// waits for the chart bar that reaches its end, or for the first one behind it. Of several days, as
// in 2D, a weekday without a bar counts there, too" (docs/pages/timeframes.md). So it is for every
// type of symbol, here for a bond, without a list of trading days.
//
// With lookahead a chart bar shows the requested bar that holds it. A pair of days that begins with a weekday without a
// bar opens with that weekday, so its opening lies ahead of its first chart bar. A request has the same answer whether
// the script writes it down, makes it on the first chart bar or makes it on any later one, also inside such a pair.
//
// A bar of another symbol comes with its own close. The chart's hours change nothing about it.
//
// The rule is recorded on TradingView. The days, the hours of the share and all prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000;

// Sunday, 16 December 2029, 17:00 in New York. All times are told in hours from here: trading day n
// opens in hour 24 n, and day 0 is Monday, 17 December.
constexpr Stamp start = 1'892'152'800'000;

struct Span {
    int opens, ends;
};

// A trading day of the chart, and from when to when it has bars, in hours from its opening.
struct Day {
    int number;
    std::vector<Span> bars;
};
const std::vector<Day> chart_days{
    {0, {{0, 6}}},
    {1, {{3, 16}, {17, 19}, {20, 21}}},  // They begin three hours late and stop three hours early.
    {2, {{0, 24}}},
    {3, {{2, 4}, {9, 10}}},
    {4, {{4, 19}}},
    {7, {{3, 7}}},                       // 24 December. The next day has no bar.
    {9, {{7, 9}, {20, 21}}},
    {10, {{0, 2}, {5, 6}, {11, 17}}},
    {11, {{3, 24}}},                     // The last bar of this week reaches its end.
    {14, {{3, 4}, {10, 15}}},            // 31 December. The next three days have no bar.
    {18, {{6, 8}, {19, 20}}},
    {21, {{3, 5}}},
    {22, {{3, 21}}},
    {23, {{1, 3}}}};

// Two weekdays each, counted anew from every 1 January. 17 December is the 251st weekday of 2029 and
// begins a pair. 31 December is the 261st: the year ends, and it stays alone.
constexpr int pairs[][2]{{0, 1}, {2, 3}, {4, 7}, {8, 9}, {10, 11}, {14, 14}, {15, 16}, {17, 18}, {21, 22}, {23, 24}};

// The bars of a request that hold a bar of the chart.
std::vector<Span> requested(const std::string& timeframe, const std::vector<int>& chart) {
    std::vector<Span> bars;
    for (const int at : chart) {
        const int day = at / 24, monday = day / 7 * 7;
        Span bar{at / 4 * 4, at / 4 * 4 + 4};  // 240 minutes
        if (timeframe == "D") bar = {24 * day, 24 * day + 24};
        if (timeframe == "W") bar = {24 * monday, 24 * monday + 120};
        if (timeframe == "2D")
            for (const auto& pair : pairs)
                if (pair[0] <= day && day <= pair[1]) bar = {24 * pair[0], 24 * pair[1] + 24};
        if (bars.empty() || bars.back().opens != bar.opens) bars.push_back(bar);
    }
    return bars;
}

struct Case {
    const char* name;
    const char *hours, *type;             // of the chart's symbol
    std::vector<int> chart;               // when its bars open
    std::vector<const char*> timeframes;  // requested of it
    // The days of another symbol, requested as "D".
    const char *other_hours = "", *other_type = "";
    std::vector<Span> other = {};
};

struct Chart final : source::PineStrategyHost {
    static constexpr const char* other = "TEST:B";
    static constexpr std::size_t known = 10;  // bars of the chart at the start of a live run
    const Case& row;
    const std::vector<Bar>& input;
    const bool ahead;  // lookahead
    // The opening of the bar that each request shows: made before the run, and then made by the script.
    using Shown = std::vector<std::optional<Stamp>>;
    std::vector<Shown> reads;  // by chart bar
    // What a request reads on a chart bar that the script made on the bar `begins` for the first time.
    struct Late {
        std::size_t begins, bar, timeframe;
        std::optional<Stamp> shown;
    };
    std::vector<Late> late;

    Chart(const Case& of, const std::vector<Bar>& bars, bool lookahead)
        : row(of), input(bars), ahead(lookahead), count_(of.timeframes.size() + (of.other.empty() ? 0 : 1)),
          shown_(2 * count_), made_(count_) {
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(of.hours);
        set_syminfo_type(of.type);
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    bool give_other() {
        if (row.other.empty()) return true;
        std::vector<Bar> days;
        std::vector<Stamp> closes;
        for (const auto& day : row.other) {
            const double price = 50 + static_cast<double>(days.size());
            days.push_back({price, price, price, price, 1, start + day.opens * hour});
            closes.push_back(start + day.ends * hour);
        }
        return set_symbol_facts(other, "timezone", "America/New_York")
            && set_symbol_facts(other, "session", row.other_hours)
            && set_symbol_facts(other, "type", row.other_type)
            && set_symbol_feed(other, "1D", days.data(), closes.data(), static_cast<int>(days.size()));
    }
    bool play(bool live) {
        if (!live) {
            run(input.data(), static_cast<int>(input.size()), "60", "60");
            return true;
        }
        bool taken = stream_begin(input.data(), static_cast<int>(known), "60", "60");
        for (auto i = known; taken && i < input.size(); ++i) {
            // Where bars are missing, the caller says that nothing traded (docs/pages/streaming.md).
            if (input[i].timestamp > input[i - 1].timestamp + hour)
                taken = stream_advance_time(input[i].timestamp);
            taken = taken && stream_push_bar(input[i]);
        }
        return taken && stream_end(false);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const char* timeframe : row.timeframes) register_security_eval(id++, timeframe, input_tf_, ahead, false);
        if (!row.other.empty()) register_security_eval(id, other, "D", input_tf_, ahead, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || ahead) shown_[static_cast<std::size_t>(id)] = bar.timestamp;
    }
    void on_source_bar(const Bar&) override {
        // As in a compiled script, a request made there takes the bars up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end && fed_ < input.size(); ++fed_)
            for (std::size_t i = 0; i < count_; ++i) {
                auto& cursor = made_[i];
                if (!cursor && i < row.timeframes.size())
                    cursor.emplace(make_runtime_security_cursor(row.timeframes[i], ahead, false, false));
                if (!cursor)
                    cursor.emplace(make_runtime_security_cursor(std::string(other), "D", ahead, false, false));
                cursor->feed({input[fed_], fed_, fed_ + 1}, [&](const Bar& bar, bool complete) {
                    if (complete || ahead) shown_[count_ + i] = bar.timestamp;
                }, [] {});
            }
        // One that begins on each chart bar so far. The run keeps it and gives it the rows, the earlier ones, too.
        auto& service = runtime_contexts();
        const auto bar = reads.size();
        for (std::size_t begins = 0; begins <= bar; ++begins)
            for (std::size_t i = 0; i < row.timeframes.size(); ++i) {
                const std::string timeframe = row.timeframes[i];
                const auto handle = service.get_or_create({begins + 1, timeframe, service.active_context()}, [&] {
                    return std::make_unique<Kept>(ahead, make_runtime_security_cursor(timeframe, ahead, false, false));
                });
                service.advance(handle, runtime_security_frontier());
                late.push_back({begins, bar, i, dynamic_cast<Kept&>(service.published(handle)).shown});
            }
        reads.push_back(shown_);
    }

private:
    struct Kept final : RuntimeContextEvaluator {
        const bool ahead;
        source::PineRuntimeSecurityCursor cursor;
        std::optional<Stamp> shown;

        Kept(bool lookahead, source::PineRuntimeSecurityCursor made) : ahead(lookahead), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || ahead) shown = bar.timestamp;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof *this; }
    };
    std::size_t count_;
    Shown shown_;
    std::vector<std::optional<source::PineRuntimeSecurityCursor>> made_;
    std::uint64_t fed_ = 0;
};

std::string text(const std::optional<Stamp>& opening) {
    return opening ? "the one from hour " + std::to_string((*opening - start) / hour) : "none";
}

// The opening of the requested bar that each chart bar shows: of the last one that is over when the chart bar ends, or
// with lookahead of the one that holds it.
std::vector<std::optional<Stamp>> wanted(const std::vector<Span>& spans, const std::vector<int>& chart, bool ahead) {
    std::vector<std::optional<Stamp>> openings;
    std::optional<Stamp> last;
    std::size_t next = 0;
    for (const int opens : chart) {
        for (; next < spans.size() && (ahead ? spans[next].opens <= opens : spans[next].ends <= opens + 1); ++next)
            last = start + spans[next].opens * hour;
        openings.push_back(last);
    }
    return openings;
}

bool check(const Case& row, bool live, bool ahead) {
    std::vector<Bar> bars;
    for (const int opens : row.chart) {
        const double price = 100 + static_cast<double>(bars.size() % 7);
        bars.push_back({price, price, price, price, 1, start + opens * hour});
    }
    const auto name = std::string(row.name) + (live ? ", live" : ", over history") + (ahead ? ", with lookahead" : "");
    Chart chart(row, bars, ahead);
    const bool played = chart.give_other() && chart.play(live);
    if (!played || chart.last_run_status() || !chart.last_error().empty() || chart.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto own = row.timeframes.size(), count = own + (row.other.empty() ? 0 : 1);
    for (std::size_t i = 0; i < 2 * count; ++i) {
        const std::string timeframe = i % count < own ? row.timeframes[i % count] : "D";
        const auto want = wanted(i % count < own ? requested(timeframe, row.chart) : row.other, row.chart, ahead);
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            const auto& got = chart.reads[bar][i];
            if (got == want[bar]) continue;
            std::cerr << "FAIL [" << name << "] " << timeframe << (i < count ? "" : ", made by the script")
                      << ", on the chart bar of hour " << row.chart[bar] << ": expected " << text(want[bar]) << ", got "
                      << text(got) << '\n';
            ok = false;
        }
    }
    // Of those that begin on a later chart bar the first wrong answer is enough for each.
    for (std::size_t i = 0; i < own; ++i) {
        const auto want = wanted(requested(row.timeframes[i], row.chart), row.chart, ahead);
        std::vector<bool> told(bars.size());
        for (const auto& read : chart.late) {
            if (read.timeframe != i || told[read.begins] || read.shown == want[read.bar]) continue;
            told[read.begins] = true;
            std::cerr << "FAIL [" << name << "] " << row.timeframes[i] << ", first made on the chart bar of hour "
                      << row.chart[read.begins] << ", on the one of hour " << row.chart[read.bar] << ": expected "
                      << text(want[read.bar]) << ", got " << text(read.shown) << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    const Case bond{"a bond", "1700-1700", "bond", [] {
        std::vector<int> opens;
        for (const auto& day : chart_days)
            for (const auto& part : day.bars)
                for (int at = part.opens; at < part.ends; ++at) opens.push_back(24 * day.number + at);
        return opens;
    }(), {"240", "D", "2D", "W"}};
    bool ok = true;
    for (const bool live : {false, true})
        for (const bool ahead : {false, true}) ok &= check(bond, live, ahead);

    // The share trades from 10:00 to 16:00: from hour 17 to hour 23 of the bond's day. On 26 December
    // its own chart stops at 13:00.
    Case share{"a share beside the bond's chart", "1700-1700", "bond", bond.chart, {}, "1000-1600", "stock"};
    Case chart_of_share{"the bond beside the share's chart", "1000-1600", "stock", {}, {}, "1700-1700", "bond"};
    for (int day = 0; day < 24; ++day) {
        if (day % 7 > 4) continue;
        share.other.push_back({24 * day + 17, 24 * day + 23});
        for (int at = 17; at < (day == 9 ? 20 : 23); ++at) chart_of_share.chart.push_back(24 * day + at);
        // A request reads no bar from before the chart's first day. The bond's day 0 opens on that Sunday.
        if (day > 0) chart_of_share.other.push_back({24 * day, 24 * day + 24});
    }
    for (const auto* row : {&share, &chart_of_share}) ok &= check(*row, false, false);
    return ok ? 0 : 1;
}
