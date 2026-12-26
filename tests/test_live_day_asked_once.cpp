#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A row of a live run nearly always lies in the day of the row before it. So beside days off, dates with hours of their own
// or a list of all trading days the run doesn't look for the day of every row. It looks with the first row behind an opening
// or a break, and the rows behind that one take what it has found. On a named date with its evening, and at a time that the
// list doesn't have, it looks for each row. The script gets what a finished run over the same rows gives it. A debug build
// counts the looks as well. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC, day 0
constexpr int day_off = 9, odd_day = 16, last_day = 25, live_from = 4;
constexpr int written(int day) { return 20300304 + day; }  // all of them lie in March

using Part = std::pair<int, int>;  // from and to, in minutes of the day, below 0 on the evening before
using Parts = std::vector<Part>;

struct Market {
    const char* what;
    const char* hours;
    Parts parts, of_the_odd_day;  // when it trades
    const char* odd_hours;        // what the run is told of the odd day, beside the day off
    std::optional<Part> listed;   // or what the list of all trading days says of it, in place of both
    int prints = 0;               // 1: the feed sends a closing print at the end of a day, 2: at each break, too
    bool seldom = false;          // the script asks for hours on the first bar of a day alone, not for half hours on each
};

const Parts& parts_on(const Market& market, int day) {
    static const Parts none;
    if (day % 7 > 4 || day == day_off) return none;
    return day == odd_day ? market.of_the_odd_day : market.parts;
}

struct Row {
    Bar bar;
    int day;
};
std::vector<Row> rows_of(const Market& market) {
    std::vector<Row> rows;
    for (int day = 0; day <= last_day; ++day) {
        const auto& parts = parts_on(market, day);
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const bool print = market.prints == 2 || (market.prints == 1 && i + 1 == parts.size());
            for (int at = parts[i].first; at < parts[i].second + (print ? 5 : 0); at += 5) {
                const double price = 1000.0 + static_cast<double>(rows.size() * 7919 % 997);
                rows.push_back({{price, price + 1, price - 1, price + 0.5, 1, monday + day * whole_day + at * minute}, day});
            }
        }
    }
    return rows;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> reads;  // at each chart bar: its own, then the last whole one of each request
    bool taken = true;

    explicit Script(const Market& market) : seldom_(market.seldom), asks_(seldom_ ? "60" : "30") {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        if (market.prints) set_syminfo_metadata("closing_prints", market.prints);
        if (seldom_) runtime_contexts().enable_history();
        if (market.listed) {
            SessionDates days;
            for (int day = 0; day <= last_day; ++day)
                if (const auto& parts = parts_on(market, day); !parts.empty()) {
                    const auto span = day == odd_day ? *market.listed : Part{parts.front().first, parts.back().second};
                    days.emplace_back(monday + day * whole_day + span.first * minute,
                                      monday + day * whole_day + span.second * minute);
                }
            taken = set_symbol_calendar(days);
        } else {
            taken = add_session_holiday(written(day_off)) && add_session_correction(written(odd_day), market.odd_hours);
        }
    }

private:
    using Values = std::vector<double>;
    static Values values_of(const Bar& bar) { return {static_cast<double>(bar.timestamp), bar.close, bar.volume}; }

    struct Request final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Values last;
        explicit Request(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            const auto take = [&](const Bar& bar, bool whole) {
                if (whole) last = values_of(bar);
            };
            cursor.feed(event, take, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!seldom_) register_security_eval(0, asks_, input_tf_, false, false);
        register_security_eval(1, "1D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) whole_[id] = values_of(bar);
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        const auto date = bar.timestamp / whole_day;
        if (seldom_ && date != std::exchange(date_, date)) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, asks_, service.active_context()}, [&] {
                return std::make_unique<Request>(make_runtime_security_cursor(asks_, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            whole_[0] = dynamic_cast<const Request&>(service.published(handle)).last;
        }
        reads.push_back(values_of(bar));
        for (const auto& one : whole_) reads.back().insert(reads.back().end(), one.begin(), one.end());
    }

    const bool seldom_;
    const char* const asks_;
    std::int64_t date_ = 0;
    Values whole_[2];
};

bool check(const Market& market) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL [" << market.hours << ", " << market.what << "]: " << what << '\n';
        return false;
    };
    const auto rows = rows_of(market);
    std::vector<Bar> bars;
    std::size_t known = 0;
    for (const auto& row : rows) {
        bars.push_back(row.bar);
        if (row.day < live_from) ++known;
    }
    Script finished(market), live(market);
    if (!finished.taken || !live.taken) return say("the run doesn't take what it is told of the days");
    finished.run(bars.data(), static_cast<int>(bars.size()), "5", "15");
    if (!finished.last_error().empty()) return say("the finished run stops: " + finished.last_error());

    bool goes = live.stream_begin(bars.data(), static_cast<int>(known), "5", "15");
#ifdef COUNTS_LOOKS
    const auto before = tz_util::ZoneRestoreScope::live_days_for_test;
#endif
    for (auto row = known; goes && row < bars.size(); ++row) goes = live.stream_push_bar(bars[row]);
#ifdef COUNTS_LOOKS
    const auto looks = static_cast<std::int64_t>(tz_util::ZoneRestoreScope::live_days_for_test - before);
#endif
    if (!goes || !live.stream_end(false)) return say("the live run stops: " + live.last_error());

    for (std::size_t i = 0; i < live.reads.size() && i < finished.reads.size(); ++i)
        if (live.reads[i] != finished.reads[i])
            return say("chart bar " + std::to_string(i) + ", " + std::to_string((finished.reads[i][0] - monday) / whole_day)
                       + " days behind the first Monday, isn't that of the finished run");
    if (live.reads.empty() || finished.reads.size() - live.reads.size() > 1)
        return say(std::to_string(live.reads.size()) + " live chart bars and " + std::to_string(finished.reads.size())
                   + " finished ones");
#ifdef COUNTS_LOOKS
    // One for each part of a day, and one for its print. On the odd day it can be one for each row, unless the list has it.
    const auto& odd = market.of_the_odd_day;
    const bool each_row = !market.listed || *market.listed != Part{odd.front().first, odd.back().second};
    std::int64_t days = 0, most = 0;
    for (int day = live_from; day <= last_day; ++day) {
        const auto parts = static_cast<std::int64_t>(parts_on(market, day).size());
        days += parts > 0;
        most += parts * (market.prints ? 2 : 1);
    }
    if (each_row)
        most += std::count_if(rows.begin(), rows.end(), [](const Row& row) { return row.day == odd_day; });
    std::cout << market.hours << ", " << market.what << ": " << looks << " looks for " << bars.size() - known
              << " live rows on " << days << " days\n";
    if (looks < days || looks > most)
        return say("expected " + std::to_string(days) + " to " + std::to_string(most) + " looks for a day, got "
                   + std::to_string(looks));
#endif
    return true;
}
}  // namespace

int main() {
    const Parts day{{570, 960}}, noon{{570, 690}, {780, 900}}, night{{-420, 960}};
    const Market markets[] = {
        {"a day off and a short day", "0930-1600", day, {{570, 780}}, "0930-1300", {}},
        {"a day off and a short day", "0930-1130,1300-1500", noon, {{570, 690}}, "0930-1130", {}},
        {"a day off and a short day", "1700-1600", night, {{-420, 780}}, "1700-1300", {}},
        {"the list of all trading days", "0930-1600", day, {{570, 780}}, "", Part{570, 780}},
        {"the list of all trading days", "0930-1130,1300-1500", noon, {{570, 690}}, "", Part{570, 690}},
        {"the list of all trading days", "1700-1600", night, {{-420, 780}}, "", Part{-420, 780}},
        // From here on the feed sends closing prints. The one in front of a break belongs to the bar that ends there.
        {"a print in front of each break", "0930-1130,1300-1500", noon, {{570, 690}}, "0930-1130", {}, 2},
        // Ahead of the opening that the list names a row doesn't know yet how early the day closes.
        {"a listed day opens late and closes early, with early rows", "0930-1600", day, {{570, 840}}, "", Part{690, 840}, 1},
        // Nor does one on the evening before.
        {"a day opens at 2:00 and closes early, with early rows", "1700-1600", night, {{-420, 780}}, "0200-1300", {}, 1},
        // The usual hours have no break, and the rows ahead of this one end with a print.
        {"a day with a break of its own", "0930-1600", day, noon, "0930-1130,1300-1500", {}, 2},
        // The rows of a day are read when the next one has begun, and its last hour ends in the middle, at 16:00.
        {"a script that asks once a day", "0930-1600", day, {{570, 780}}, "0930-1300", {}, 1, true},
    };
    int red = 0;
    for (const auto& market : markets) red += !check(market);
    return red ? 1 : 0;
}
