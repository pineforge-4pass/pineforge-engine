#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A request inside the expression of another one runs as on a chart of the outer timeframe"
// (docs/pages/mtf.md), and there one for a shorter timeframe with lookahead reads "the one at the chart
// bar's opening" (the same page). So inside a requested day, or two of them, it shows the first shorter bar.
//
// The run's list of all trading days says which one that is. A night counts for the next date that trades
// here. The list names a Saturday, so Friday's evening is the Saturday's and the Saturday's evening is
// Monday's. The hours alone know no Saturday and count both evenings for Monday. The list also leaves a
// Thursday out, so Wednesday's evening is Friday's. The exchange's daily bars date the days as well, but
// their file can end before all this. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;

// An hour of a day, in UTC. Day 0 is Monday, 6 January 2025, day 5 a Saturday and day 10 the Thursday off.
constexpr Stamp at(int day, int hour) { return 1'736'121'600'000 + (day * 24 + hour) * 60 * minute; }

// The dates that trade, from the first one of the year on. The rows begin with day 0 and end with day 15.
const std::vector<int> dates{-4, -3, 0, 1, 2, 3, 4, 5, 7, 8, 9, 11, 14, 15, 16};
constexpr int first_date = 2, last_date = 13;  // their places in the list

// From 17:00 to 01:00 and from 09:00 to 15:00 a date has 14 hours, so 28 rows of half an hour. The k-th row
// trades at k, and a chart bar of an hour has two of them.
constexpr int day_rows = 28, chart_rows = 2, warmup = 3 * day_rows;

struct Request {
    std::string outer;
    bool ahead;  // with lookahead, as the inner one always has
    std::string inner;
    int inner_rows;
};
const std::vector<Request> requests{{"D", false, "120", 4},
                                    {"D", true, "120", 4},
                                    {"D", false, "240", 8},
                                    {"2D", false, "120", 4},
                                    {"2D", true, "120", 4}};

// The exchange's daily bars, each stamped at the midnight of its date.
enum File { None, EndsEarly, Whole };
constexpr const char* file_names[]{"no file", "a file that ends with the first Wednesday", "a file of all days"};
// Whether the outer request is known before the run or made while it goes on. In a live run the first three
// dates are known at the beginning.
enum Way { Known, Made, Live };
constexpr const char* way_names[]{"known before the run", "made during the run", "a live run"};

std::string rows_of(int first, int last) { return std::to_string(first) + '-' + std::to_string(last); }

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::string> reads;  // what each chart bar shows

    Script(const Request& request, Way way) : request_(request), made_(way == Made) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1700-0100,0900-1500");
        runtime_contexts().enable_history();
    }
    // The expression of the outer request: its rows, and those of the shorter bar.
    std::string calculate(const Bar& outer) {
        return words(outer) + ": " + ask(2, request_.inner, true, false);
    }
    static std::string words(const Bar& bar) {
        return rows_of(static_cast<int>(bar.open), static_cast<int>(bar.close));
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!made_) register_security_eval(0, request_.outer, input_tf_, request_.ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        const auto value = calculate(bar);
        if (!complete && !request_.ahead) return;
        shown_ = value;
        if (current_request_delivery(0).eligible) selected_ = value;
    }
    void on_source_bar(const Bar&) override {
        if (made_) reads.push_back(ask(1, request_.outer, request_.ahead, true));
        else reads.push_back(current_request_read(0).action == source::PineRequestReadAction::Selected ? selected_
                                                                                                       : shown_);
    }
    std::string ask(std::uint64_t place, const std::string& timeframe, bool ahead, bool outer);

    const Request& request_;
    const bool made_;
    std::string shown_, selected_;
};

// What generated code builds for a request that is made while the script runs.
struct Cursor final : RuntimeContextEvaluator {
    Script& script;
    const bool ahead, outer;
    source::PineRuntimeSecurityCursor cursor;
    std::string shown, selected;

    Cursor(Script& owner, bool lookahead, bool around, source::PineRuntimeSecurityCursor made)
        : script(owner), ahead(lookahead), outer(around), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            const auto value = outer ? script.calculate(bar) : Script::words(bar);
            if (!complete && !ahead) return;
            shown = value;
            if (script.current_request_delivery(cursor).eligible) selected = value;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

std::string Script::ask(std::uint64_t place, const std::string& timeframe, bool ahead, bool outer) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
        return std::make_unique<Cursor>(*this, ahead, outer,
                                        make_runtime_security_cursor(timeframe, ahead, false, false));
    });
    service.advance(handle, runtime_security_frontier());
    const auto& made = dynamic_cast<Cursor&>(service.published(handle));
    return current_request_read(made.cursor).action == source::PineRequestReadAction::Selected ? made.selected
                                                                                               : made.shown;
}

// With lookahead a chart bar shows the days that hold it, else the last ones that are over with it.
std::string expected(const Request& request, int chart_first) {
    const int width = (request.outer == "2D" ? 2 : 1) * day_rows;
    const int place = request.ahead ? (chart_first - 1) / width : (chart_first + chart_rows - 1) / width - 1;
    if (place < 0) return "";
    const int first = place * width + 1;
    return rows_of(first, first + width - 1) + ": " + rows_of(first, first + request.inner_rows - 1);
}

bool check(const Request& request, File file, Way way) {
    std::vector<Bar> rows, official;
    SessionDates listed;
    for (int place = 0; place < static_cast<int>(dates.size()); ++place) {
        const auto index = static_cast<std::size_t>(place);
        const int date = dates[index], evening = place ? dates[index - 1] : date - 2;
        listed.emplace_back(at(evening, 17), at(date, 15));
        if (place < first_date || place > last_date) continue;
        const auto trade = [&](Stamp from, Stamp until) {
            for (Stamp open = from; open < until; open += 30 * minute) {
                const auto k = static_cast<double>(rows.size() + 1);
                rows.push_back({k, k, k, k, 1, open});
            }
        };
        trade(at(evening, 17), at(evening, 25));
        trade(at(date, 9), at(date, 15));
        const auto last = static_cast<double>(rows.size()), first = last - day_rows + 1;
        if (file == Whole || (file == EndsEarly && last <= warmup))
            official.push_back({first, last, first, last, day_rows, at(date, 0)});
    }

    Script script(request, way);
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [" << request.outer << (request.ahead ? " with lookahead" : "") << " around "
                         << request.inner << " with lookahead; " << way_names[way] << "; " << file_names[file]
                         << "]: ";
    };
    const int count = static_cast<int>(rows.size());
    bool ran = script.set_symbol_calendar(listed)
        && (official.empty()
            || script.set_native_security_feed("D", official.data(), static_cast<int>(official.size())));
    if (ran && way == Live) {
        ran = script.stream_begin(rows.data(), warmup, "30", "60");
        for (std::size_t i = warmup; ran && i < rows.size(); ++i) {
            // A live run asks to be told that a stretch without bars is over.
            if (rows[i].timestamp - rows[i - 1].timestamp > 30 * minute)
                ran = script.stream_advance_time(rows[i].timestamp);
            ran = ran && script.stream_push_bar(rows[i]);
        }
        ran = ran && script.stream_end(false);
    } else if (ran) {
        script.run(rows.data(), count, "30", "60");
        ran = script.last_run_status() == 0;
    }
    const auto chart_bars = static_cast<std::size_t>(count / chart_rows);
    if (!ran || !script.last_error().empty() || script.reads.size() != chart_bars) {
        say("NOT COMPARED") << "expected " << chart_bars << " chart bars without an error, got "
                            << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0, at_bar = 0;
    for (std::size_t bar = 0; bar < chart_bars; ++bar) {
        if (script.reads[bar] == expected(request, static_cast<int>(bar) * chart_rows + 1)) continue;
        if (wrong++ == 0) at_bar = bar;
    }
    if (!wrong) return true;
    const int first = static_cast<int>(at_bar) * chart_rows + 1;
    say("FAIL") << wrong << " of " << chart_bars << " chart bars, the first has the rows "
                << rows_of(first, first + chart_rows - 1) << ": expected '" << expected(request, first)
                << "', got '" << script.reads[at_bar] << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Request& request : requests)
        for (const File file : {None, EndsEarly, Whole})
            for (const Way way : {Known, Made, Live}) {
                // A live run takes no bars of the exchange. With lookahead it shows a day as far as the rows go.
                if (way == Live && (request.ahead || file != None)) continue;
                ok &= check(request, file, way);
            }
    return ok ? 0 : 1;
}
