#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A daily bar that is stamped between two sessions "counts for the session that opens next", in every request and on a
// chart that the run joins from such days (docs/pages/mtf.md). In a file with each bar at the close in front of its day
// a Saturday's lies at Friday's close, "and a Saturday that trades counts by its own bar, in its own month". So it does
// where the run is told that the Friday is a day off and nobody tells it of the Saturday. The lists go on with the
// Monday there. Taken for that Monday's, the Saturday's bar would end the month one day early, since the Monday is its
// last day, the week would lose it, and on a chart of days it would last until Monday's close. The dates and the prices
// are made up: the days that trade count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
// Six weeks from a Monday to a Friday. 108 weekdays of the year lie in front of them, so a pair of days begins with the
// first one, and three days do.
constexpr Stamp first = on(6, 2), last = on(7, 11), day_off = on(6, 27), saturday = on(6, 28);
constexpr int days_before = 108;

struct Hours {
    const char* text;
    int closes;  // in minutes from midnight
};
constexpr Hours markets[]{{"1800-1700", 1020}, {"1800-1700:23456", 1020}, {"1700-1600:23456", 960},
                          {"0930-1600:23456", 960}};

struct Request {
    std::string timeframe;
    bool ahead;
};
enum class Way { written, made, live };  // in the script's text, while the script runs, or the first in a live run
constexpr const char* way_names[]{"written in the script", "made while the script runs", "in a live run"};

struct File {
    std::vector<Stamp> dates;
    std::vector<Bar> rows;
};
File file_of(const Hours& hours) {
    File file;
    for (Stamp date = first; date <= last; ++date) {
        const bool weekday = (date - first) % 7 < 5;
        if (date == day_off || (!weekday && date != saturday)) continue;
        file.dates.push_back(date);
        const auto price = static_cast<double>(file.dates.size());
        file.rows.push_back({price, price, price, price, 1, ((date - 1) * 1440 + hours.closes) * minute});
    }
    return file;
}

Stamp period(const File& file, const std::string& timeframe, std::size_t day) {
    const auto date = file.dates[day];
    if (timeframe == "M") return date < on(7, 1) ? 6 : 7;
    if (timeframe == "W" || timeframe == "1W") return (date - first) / 7;
    return (days_before + static_cast<Stamp>(day)) / (timeframe == "2D" ? 2 : timeframe == "3D" ? 3 : 1);
}

struct Days {
    int first = 0, last = 0;  // their numbers, zeros for no bar
};
// What a request shows on the chart bar that holds the days from `begins` to `ends`: with lookahead the bar that holds
// the first of them, else the last one that is over by the last of them.
Days expected(const File& file, const Request& request, std::size_t begins, std::size_t ends) {
    const auto of = [&](std::size_t day) { return period(file, request.timeframe, day); };
    auto to = begins;
    if (request.ahead) {
        while (to + 1 < file.dates.size() && of(to + 1) == of(begins)) ++to;
    } else {
        for (to = ends + 1; to > 0 && of(to) == of(to - 1);) --to;
        if (to == 0) return {};
        --to;
    }
    auto from = to;
    while (from > 0 && of(from - 1) == of(to)) --from;
    return {static_cast<int>(from) + 1, static_cast<int>(to) + 1};
}

struct Script final : source::PineStrategyHost {
    const std::vector<Request> asked;
    const bool made;
    std::vector<std::vector<Days>> reads;  // by chart bar and request
    std::vector<Stamp> closes;             // of each chart bar

    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Days shown;
        explicit Made(source::PineRuntimeSecurityCursor request) : cursor(std::move(request)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) shown = days_of(bar);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Hours& hours, const char* type, std::vector<Request> requests, bool while_it_runs)
        : asked(std::move(requests)), made(while_it_runs), now_(asked.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
        if (type) set_syminfo_type(type);
        runtime_contexts().enable_history();
    }

private:
    static Days days_of(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !made && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || asked[i].ahead) now_[i] = days_of(bar);
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; made && i < asked.size(); ++i) {
            const auto handle = service.get_or_create({i, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.push_back(now_);
        closes.push_back(chart_time_close());
    }

    std::vector<Days> now_;
};

bool check(const Hours& hours, const char* type, const std::string& chart, Way way,
           const std::vector<Request>& asked) {
    const auto file = file_of(hours);
    const auto count = file.rows.size();
    const auto name = std::string(hours.text) + (type ? std::string(" ") + type : "") + ", chart " + chart + ", "
        + way_names[static_cast<int>(way)];
    Script script(hours, type, asked, way == Way::made);
    bool taken = script.add_session_holiday(20310627);
    std::vector<std::pair<std::size_t, std::size_t>> bars;  // the first and the last day of each chart bar
    for (std::size_t begins = 0; begins < count; begins = bars.back().second + 1) {
        auto ends = begins;
        while (ends + 1 < count && period(file, chart, ends + 1) == period(file, chart, begins)) ++ends;
        bars.emplace_back(begins, ends);
    }
    if (way == Way::live) {
        // The days up to the Thursday are history.
        constexpr int known = 19;
        taken = taken && script.stream_begin(file.rows.data(), known, "1D", chart);
        for (std::size_t day = known; taken && day < count; ++day) taken = script.stream_push_bar(file.rows[day]);
        taken = taken && script.stream_end();
    } else if (taken) {
        script.run(file.rows.data(), static_cast<int>(count), "1D", chart);
    }
    if (!taken || !script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars and no error, got "
                  << script.reads.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // The file ends with the last bar: what is over there isn't asked.
    for (std::size_t i = 0; i < asked.size(); ++i)
        for (std::size_t bar = 0; bar + 1 < bars.size(); ++bar) {
            const auto want = expected(file, asked[i], bars[bar].first, bars[bar].second), got = script.reads[bar][i];
            if (got.first == want.first && got.last == want.last) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on bar " << bar + 1 << ", the days "
                      << bars[bar].first + 1 << " to " << bars[bar].second + 1 << ": expected the days " << want.first
                      << " to " << want.last << ", got " << got.first << " to " << got.last << '\n';
            break;
        }
    if (chart != "1D") return ok;
    const auto day = std::find(file.dates.begin(), file.dates.end(), saturday) - file.dates.begin();
    const auto want = saturday * 1440 + hours.closes, got = script.closes[static_cast<std::size_t>(day)] / minute;
    if (got == want) return ok;
    std::cerr << "FAIL [" << name << "] the Saturday's own bar: expected its close " << want << " minutes from 1970 on,"
              << " got " << got << ", " << (got - want) / 60 << " hours later\n";
    return false;
}
}  // namespace

int main() {
    const std::vector<Request> of_days{{"M", false}, {"M", true}, {"W", false}, {"W", true},
                                       {"2D", false}, {"2D", true}, {"3D", false}, {"3D", true}};
    bool ok = true;
    // Without a type the hours and the lists count the days, with one the bars can show them.
    for (const char* const type : {static_cast<const char*>(nullptr), "futures"})
        for (const Hours& hours : markets) {
            for (const Way way : {Way::written, Way::made}) {
                ok &= check(hours, type, "1D", way, of_days);
                ok &= check(hours, type, "1W", way, {{"M", false}, {"M", true}, {"2D", false}, {"3D", false}});
            }
            ok &= check(hours, type, "1D", Way::live, {{"M", false}});
        }
    return ok ? 0 : 1;
}
