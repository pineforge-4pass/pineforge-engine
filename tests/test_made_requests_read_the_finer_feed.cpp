#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A chart can have two feeds of finer bars beside it, such as one of 5 minutes and one of a minute. "The second serves
// the requests finer than the first feed and a whole multiple of its own timeframe" (docs/pages/mtf.md), whether the
// text of the script names such a request or the script makes it while it runs, and in whatever order the feeds are
// handed in. So an array of 2 minutes has every bar that closes in the chart bar: "A bar belongs to the chart bar in
// which it closes, even if it opens earlier". Without lookahead a value is the last one of them, and with lookahead it
// is the one that a request of the script's text shows beside the finer feed alone. The run doesn't say that the bars
// are missing, or that the first feed doesn't divide them.
// The dates and the prices are made up: a row of half a minute opens at its number and closes half a point above it.

namespace {
using namespace pineforge;

constexpr int width = 30, day = 8 * 3600;  // in seconds: a row, and the hours of a date from 9:00 on
constexpr std::int64_t wednesday = native_calendar::native_civil_days(2030, 3, 6);
constexpr int rows_of_day = day / width, dates = 2;

std::vector<Bar> bars_of(int seconds) {
    std::vector<Bar> bars;
    for (int row = 0; row < dates * rows_of_day; ++row) {
        const double opens = row + 1, closes = row + 1.5;
        const int time = row % rows_of_day * width;
        if (time % seconds == 0) {
            const auto open = (wednesday + row / rows_of_day) * 86'400 + 9 * 3600 + time;
            bars.push_back({opens, closes, opens, closes, 0, open * 1000});
        }
        bars.back().high = bars.back().close = closes;
        bars.back().volume += 1;
    }
    return bars;
}

enum class Form { array, plain, ahead };
constexpr const char* names[]{"as an array", "without lookahead", "with lookahead"};
struct Request {
    std::string timeframe;
    int seconds;
    Form form;
};
using Read = std::vector<double>;  // the opening and the close of each bar that a request shows

struct Shown {
    Read now, named;
    void take(const Bar& bar, bool complete, Form form) {
        if (!complete && form != Form::ahead) return;
        if (form != Form::array) now.clear();
        now.insert(now.end(), {bar.open, bar.close});
    }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    std::vector<std::vector<Read>> reads;  // by chart bar: of each request the written one and the made one

    explicit Script(const std::vector<Request>& requests) : asked(requests), written_(requests.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1700");
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        const Form form;
        source::PineRuntimeSecurityCursor cursor;
        Shown shown;

        Made(Script& its, Form asks, source::PineRuntimeSecurityCursor made)
            : script(its), form(asks), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope scope(script, cursor);
                shown.take(bar, complete, form);
                if (form != Form::array && script.current_request_delivery(cursor).eligible) shown.named = shown.now;
            }, [&] {
                if (form == Form::array) shown.now.clear();
            });
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    std::vector<Shown> written_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked.size(); ++i) {
            const int id = static_cast<int>(i);
            if (asked[i].form == Form::array) register_security_lower_tf_eval(id, asked[i].timeframe, input_tf_);
            else register_security_eval(id, asked[i].timeframe, input_tf_, asked[i].form == Form::ahead, false);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        auto& shown = written_[place];
        const bool array = asked[place].form == Form::array;
        if (array && complete && security_lower_tf_sub_bar_index(id) == 0) shown.now.clear();
        shown.take(bar, complete, asked[place].form);
        if (!array && current_request_delivery(id).eligible) shown.named = shown.now;
    }
    void clear_security(int id) override { written_[static_cast<std::size_t>(id)].now.clear(); }
    void on_source_bar(const Bar&) override {
        constexpr auto selected = source::PineRequestReadAction::Selected;
        auto& service = runtime_contexts();
        reads.emplace_back();
        for (std::size_t i = 0; i < asked.size(); ++i) {
            const auto& [timeframe, seconds, form] = asked[i];
            const bool array = form == Form::array;
            const bool named = !array && current_request_read(static_cast<int>(i)).action == selected;
            reads.back().push_back(named ? written_[i].named : written_[i].now);
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(*this, asked[i].form,
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].form == Form::ahead, false,
                                                 asked[i].form == Form::array));
            });
            service.advance(handle, runtime_security_frontier());
            const Made& made = dynamic_cast<const Made&>(service.published(handle));
            const bool first = !array && current_request_read(made.cursor).action == selected;
            reads.back().push_back(first ? made.shown.named : made.shown.now);
        }
    }
};

struct Chart {
    int minutes;
    const char *first, *second;     // the timeframes of the feeds
    int first_width, second_width;  // in seconds
    std::vector<std::pair<const char*, int>> lengths;
};

std::string text(const Read& read) {
    std::string out = std::to_string(read.size() / 2) + " bars";
    for (std::size_t i = 0; i < std::min<std::size_t>(read.size(), 6); ++i) out += ' ' + std::to_string(read[i]);
    return out;
}

enum class Way { finer_alone, in_order, finer_first };
constexpr const char* ways[]{"the finer feed alone", "two feeds", "two feeds, the finer one handed in first"};

// `ahead`: what the requests with lookahead show beside the finer feed alone. That run fills it.
bool check(const Chart& chart, Way way, std::vector<std::vector<Read>>& ahead) {
    std::vector<Request> asked;
    for (const auto& [timeframe, seconds] : chart.lengths)
        for (const Form form : {Form::array, Form::plain, Form::ahead}) asked.push_back({timeframe, seconds, form});
    const auto timeframe = std::to_string(chart.minutes);
    const auto name = "a chart of " + timeframe + " minutes beside " + ways[static_cast<int>(way)] + " ("
        + (way == Way::finer_alone ? "" : std::string(chart.first) + " and ") + chart.second + ")";
    const auto bars = bars_of(chart.minutes * 60), first = bars_of(chart.first_width),
        second = bars_of(chart.second_width);
    const auto count = [](const std::vector<Bar>& all) { return static_cast<int>(all.size()); };
    Script script(asked);
    const auto hand_first = [&] { return script.set_aux_security_feed(first.data(), count(first), chart.first); };
    const auto hand_second = [&] {
        return script.set_aux_security_finer_feed(second.data(), count(second), chart.second);
    };
    if (way == Way::finer_alone ? script.set_aux_security_feed(second.data(), count(second), chart.second)
            : way == Way::in_order ? hand_first() && hand_second() : hand_second() && hand_first())
        script.run(bars.data(), count(bars), timeframe, timeframe);
    if (!script.last_error().empty() || script.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << bars.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    if (way == Way::finer_alone) {
        ahead.assign(bars.size(), std::vector<Read>(asked.size()));
        for (std::size_t bar = 0; bar < bars.size(); ++bar)
            for (std::size_t i = 0; i < asked.size(); ++i) ahead[bar][i] = script.reads[bar][2 * i];
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& [asks, seconds, form] = asked[i];
        std::vector<Read> want(bars.size());
        for (const Bar& one : bars_of(seconds)) {
            const auto last_row = static_cast<int>(one.close - 1);  // counted from 0
            const int bar = last_row / rows_of_day * (day / (chart.minutes * 60))
                + last_row % rows_of_day * width / (chart.minutes * 60);
            auto& shown = want[static_cast<std::size_t>(bar)];
            if (form != Form::array) shown.clear();
            shown.insert(shown.end(), {one.open, one.close});
        }
        for (const bool made : {false, true})
            for (std::size_t bar = 0; bar < bars.size(); ++bar) {
                const Read& right = form == Form::ahead ? ahead[bar][i] : want[bar];
                const Read& got = script.reads[bar][2 * i + made];
                if (got == right) continue;
                ok = false;
                std::cerr << "FAIL [" << name << "] \"" << asks << "\" " << names[static_cast<int>(form)]
                          << (made ? ", made while the script runs" : ", in the script's text") << ", chart bar " << bar
                          << ": expected " << text(right) << ", got " << text(got) << '\n';
                break;
            }
    }
    const std::string told = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    for (const char* const word : {"request_bars_not_loaded", "request_timeframe_not_multiple"}) {
        // One feed of half minutes or of minutes divides every request here, and so does the feed that each one reads.
        if (told.find(word) == std::string::npos) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "]: expected no warning " << word << ", got " << told << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<std::pair<const char*, int>> minutes{{"1", 60}, {"2", 120}, {"3", 180}, {"5", 300}, {"10", 600}};
    const std::vector<Chart> charts{{5, "1", "30S", 60, 30, {{"30S", 30}, {"1", 60}, {"2", 120}}},
                                    {15, "5", "1", 300, 60, minutes},
                                    {30, "5", "1", 300, 60, minutes},
                                    {60, "5", "1", 300, 60, minutes}};
    bool ok = true;
    for (const Chart& chart : charts) {
        std::vector<std::vector<Read>> ahead;
        for (const Way way : {Way::finer_alone, Way::in_order, Way::finer_first}) ok &= check(chart, way, ahead);
    }
    return ok ? 0 : 1;
}
