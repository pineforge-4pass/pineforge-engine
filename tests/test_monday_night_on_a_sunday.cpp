#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With a night ahead of the day the hours put the night of a Monday on Friday's evening where they name
// their days (docs/pages/report-schema.md, session_days_not_named). A market such as that of corn trades it
// on Sunday's evening all the same, and its rows show it: Monday's day and its week begin with the first of
// them. So a requested day or week that the data hold from this row on is a whole one, and with lookahead it
// shows from that row on. On a chart of days or weeks a shorter request with lookahead shows the bar "at the
// chart bar's opening" (docs/pages/mtf.md), the first one of Monday's own rows and none of Friday's. A
// request inside another one reads the week that opens there. It is the same for a request that is known
// before the run and for one that the script makes, and where the run has the list of all trading days or
// the exchange's own daily bars.
// Two things stay as they are: a night that does come on Friday's evening opens Monday's day there, and data
// that begin by day don't hold that Monday whole. A single bar outside the hours, on a Saturday at 16:00,
// shows nothing of all this. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7);  // two weeks from here on

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    bool sunday;                            // the evening of Monday's night, else Friday's
    bool listed = false;                    // the run has the list of all trading days
    bool by_day = false;                    // the data begin with Monday's day part
    bool official = false;                  // the run has the exchange's own daily bars
    bool stray = false;                     // each Saturday has a bar outside the hours
};
constexpr Market markets[]{{"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true},
                           {"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true, true},
                           {"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true, false, true},
                           {"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true, false, false, true},
                           {"1900-0745,0830-1320:23456", 1140, 1905, 510, 800, true, false, false, false, true},
                           {"1900-0745U0830-1320:23456", 1140, 1905, 510, 800, true},
                           {"1900-0745,0830-1320", 1140, 1905, 510, 800, true},
                           {"1500-0500,0845-1345:23456", 900, 1740, 525, 825, false}};

// The bar outside the hours before each of the two weeks.
constexpr Stamp strays[]{((monday - 2) * 1440 + 960) * minute, ((monday + 5) * 1440 + 960) * minute};

// Rows of half an hour. Each one trades at its number.
struct Tape {
    std::vector<Bar> fed;  // what the run gets: the rows, with the bars outside the hours
    std::vector<Bar> rows;
    std::vector<Stamp> dates;   // the trading date of each row
    SessionDates days;          // when each trading day opens and closes
    std::vector<Bar> official;  // a bar for each of them, stamped with its first row
};
Tape tape_of(const Market& market) {
    Tape tape;
    for (Stamp date = monday; date < monday + 14; ++date) {
        const auto weekday = (date - monday) % 7;
        if (weekday > 4) continue;
        const auto add = [&](Stamp on, int from, int until) {
            for (int at = from; at < until; at += 30) {
                const double price = 100 + static_cast<double>(tape.rows.size());
                tape.rows.push_back({price, price, price, price, 1, (on * 1440 + at) * minute});
                tape.dates.push_back(date);
            }
        };
        const auto begins = tape.rows.size();
        if (!market.by_day || date != monday)
            add(weekday || market.sunday ? date - 1 : date - 3, market.evening, market.night_end);
        add(date, market.opens, market.closes);
        const Bar first = tape.rows[begins], last = tape.rows.back();
        tape.days.emplace_back(first.timestamp, (date * 1440 + market.closes) * minute);
        tape.official.push_back({first.open, last.high, first.low, last.close,
                                 static_cast<double>(tape.rows.size() - begins), first.timestamp});
    }
    tape.fed = tape.rows;
    for (std::size_t i = 0; market.stray && i < std::size(strays); ++i)
        tape.fed.insert(std::find_if(tape.fed.begin(), tape.fed.end(),
                                     [&](const Bar& row) { return row.timestamp > strays[i]; }),
                        Bar{1, 1, 1, 1, 1, strays[i]});
    return tape;
}

struct Request {
    const char* timeframe;
    bool ahead;
    const char* inside = nullptr;  // the timeframe of a request with lookahead that its expression makes
};
struct Chart {
    const char* timeframe;
    std::vector<Request> asked;
};
std::vector<Chart> charts() {
    return {{"30", {{"D", false}, {"D", true}, {"W", false}, {"W", true}, {"D", true, "W"}}},
            {"1D", {{"90", true}, {"D", true}, {"W", true}, {"D", true, "W"}}},
            {"1W", {{"90", true}, {"D", true}}}};
}

// The day or the week of a trading date, as a number that grows.
Stamp period_of(const std::string& timeframe, Stamp date) {
    return timeframe.back() == 'W' ? (date - monday) / 7 : timeframe.back() == 'D' ? date : -1;
}

// A bar as one number: its last price and how many rows it holds.
double number_of(double close, double rows) { return close * 1000 + rows; }
std::string words_of(double number) {
    if (std::isnan(number)) return "nothing";
    const auto whole = static_cast<long>(number);
    return std::to_string(whole / 1000) + " of " + std::to_string(whole % 1000) + " rows";
}

// What a request shows on the chart bar that opens with the row `first`.
double expected(const Market& market, const Tape& tape, const Request& request, std::size_t first) {
    const std::string timeframe = request.inside ? request.inside : request.timeframe;
    const auto bar = [&](std::size_t from, std::size_t last) {
        return number_of(tape.rows[last].close, static_cast<double>(last - from + 1));
    };
    if (timeframe == "90") return bar(first, first + 2);
    const auto period = [&](std::size_t row) { return period_of(timeframe, tape.dates[row]); };
    // With lookahead the last one that has begun, else the last one that is over.
    double shown = none;
    for (std::size_t from = 0, row = 0; row < tape.rows.size(); ++row) {
        if (row && period(row) != period(row - 1)) from = row;
        const bool ends = row + 1 == tape.rows.size() || period(row + 1) != period(row);
        // One that began before the data isn't there.
        if (ends && !(market.by_day && from == 0) && (request.ahead ? from : row) <= first) shown = bar(from, row);
    }
    return shown;
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::vector<double>> reads;  // of each chart bar in the hours

    Script(const std::vector<Request>& asked, bool during)
        : asked_(asked), during_(during), shown_(asked.size(), none), selected_(shown_) {
        set_syminfo_timezone("UTC");
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }
    // The expression of a request: its bar, or what the request inside it shows there.
    double calculate(const Request& request, const Bar& bar) {
        return request.inside ? ask(100, {request.inside, true}) : number_of(bar.close, bar.volume);
    }
    double ask(std::uint64_t place, const Request& request);

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during_ && i < asked_.size(); ++i)
            register_security_eval(static_cast<int>(i), asked_[i].timeframe, input_tf_, asked_[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        const double value = calculate(asked_[i], bar);
        if (!complete && !asked_[i].ahead) return;
        shown_[i] = value;
        if (current_request_delivery(id).eligible) selected_[i] = value;
    }
    void on_source_bar(const Bar&) override {
        auto read = shown_;
        for (std::size_t i = 0; i < asked_.size(); ++i) {
            if (during_) read[i] = ask(i, asked_[i]);
            else if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                read[i] = selected_[i];
        }
        if (std::find(std::begin(strays), std::end(strays), current_bar_.timestamp) == std::end(strays))
            reads.push_back(std::move(read));
    }

    const std::vector<Request>& asked_;
    const bool during_;  // whether the script makes its requests while it runs
    std::vector<double> shown_, selected_;
};

// What generated code builds for a request that is made while the script runs.
struct Made final : RuntimeContextEvaluator {
    Script& script;
    const Request request;
    source::PineRuntimeSecurityCursor cursor;
    double shown = none, selected = none;

    Made(Script& owner, const Request& asked, source::PineRuntimeSecurityCursor made)
        : script(owner), request(asked), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            const double value = script.calculate(request, bar);
            if (!complete && !request.ahead) return;
            shown = value;
            if (script.current_request_delivery(cursor).eligible) selected = value;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

double Script::ask(std::uint64_t place, const Request& request) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({1 + place, request.timeframe, service.active_context()}, [&] {
        return std::make_unique<Made>(*this, request,
                                      make_runtime_security_cursor(request.timeframe, request.ahead, false, false));
    });
    service.advance(handle, runtime_security_frontier());
    const auto& made = dynamic_cast<Made&>(service.published(handle));
    return current_request_read(made.cursor).action == source::PineRequestReadAction::Selected ? made.selected
                                                                                               : made.shown;
}

bool check(const Market& market, const Chart& chart, bool during) {
    const auto tape = tape_of(market);
    Script script(chart.asked, during);
    script.set_syminfo_session(market.hours);
    const bool told = (!market.listed || script.set_symbol_calendar(tape.days))
        && (!market.official || script.set_native_security_feed("D", tape.official.data(),
                                                                static_cast<int>(tape.official.size())));
    if (told) script.run(tape.fed.data(), static_cast<int>(tape.fed.size()), "30", chart.timeframe);
    std::vector<std::size_t> opens;  // the first row of each chart bar
    for (std::size_t row = 0; row < tape.rows.size(); ++row)
        if (!row || period_of(chart.timeframe, tape.dates[row]) < 0
            || period_of(chart.timeframe, tape.dates[row]) != period_of(chart.timeframe, tape.dates[row - 1]))
            opens.push_back(row);
    const auto name = std::string(market.hours) + (market.listed ? ", all trading days listed" : "")
        + (market.by_day ? ", data from Monday's day part on" : "")
        + (market.official ? ", the exchange's daily bars" : "")
        + (market.stray ? ", a bar on each Saturday outside the hours" : "") + ", chart " + chart.timeframe
        + (during ? ", made during the run" : "");
    if (!told || script.last_run_status() || !script.last_error().empty() || script.reads.size() != opens.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << opens.size() << " chart bars without an error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < chart.asked.size(); ++i) {
        const Request& request = chart.asked[i];
        std::size_t wrong = 0, at = 0;
        for (std::size_t bar = 0; bar < opens.size(); ++bar) {
            const double want = expected(market, tape, request, opens[bar]), got = script.reads[bar][i];
            if (got == want || (std::isnan(got) && std::isnan(want))) continue;
            if (wrong++ == 0) at = bar;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << ", " << request.timeframe << (request.ahead ? ", lookahead" : "")
                  << (request.inside ? std::string(", ") + request.inside + " inside" : "") << ": " << wrong
                  << " chart bars, the first is number " << at << ": expected "
                  << words_of(expected(market, tape, request, opens[at])) << ", got "
                  << words_of(script.reads[at][i]) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts()) {
            // A longer chart bar begins with the data, whatever they lack of it. It also holds the bar
            // outside the hours, as its first one.
            if ((market.by_day || market.stray) && chart.timeframe != std::string("30")) continue;
            for (const bool during : {false, true}) ok &= check(market, chart, during);
        }
    return ok ? 0 : 1;
}
