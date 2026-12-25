#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// "Without any named day off, a run on hours with a night in front of the day counts for "2D" and "3D" only the
// weekdays that have bars by day" (docs/pages/timeframes.md). The night in front of a day off belongs to the next
// date that trades, as recorded on TradingView, and so no weekday between that night and its date counts. In two
// kinds of scenes one of them did.
//
// Behind a Friday off, or behind a week off, a Saturday trades, and so does the Monday behind it. That Saturday is
// Monday's, as recorded on TradingView, and so is the night in front of the days off: one date from that night to
// Monday's close, as "D" has it. A Saturday ahead of a week with a day off is its Monday's all the same.
//
// The data begin with the night in front of a Monday off, and an entry of the run gives this night to its date:
// Tuesday or, behind two days off, Wednesday. Without the entry the days off didn't count. With it they did, and so
// a run that was told more counted wrong. The night can open earlier than usual by that entry.
//
// The same hours can have one entry for Monday and one for the other weekdays. On those a run that nobody told of a day
// off died at its start, as soon as a request of several days read the first row behind the night in front of it.
//
// So "D", "2D", "3D" and "5D" say the same whether or not the run is told of the days off, with lookahead and without
// it, for a request in the script's text and for one that the script makes while it runs. The bars of a chart of "2D"
// are these pairs. The dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// A time of a day in January 2030, in minutes. The 1st is a Tuesday, and the 7th a Monday.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2030, 1, 1) + day - 1) * 1440 + minutes) * minute;
}

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
    const char* entries[3];                 // Friday's evening given to Tuesday, to Wednesday, and early to Tuesday
};
constexpr Market markets[]{
    {"1700-0100,0900-1500", 1020, 1500, 540, 900,
     {"1700F4-0100F3,0900-1500", "1700F5-0100F4,0900-1500", "1600F4-0100F3,0900-1500"}},
    {"1500-0500,0845-1345", 900, 1740, 525, 825,
     {"1500F4-0500F3,0845-1345", "1500F5-0500F4,0845-1345", "1400F4-0500F3,0845-1345"}}};
// The second ones, each weekday by its entry. A minute more for the close changes no row.
constexpr Market by_weekday{
    "1500F-0500,0845-1345E0845-1346:3456|1500F3-0500F2,0845-1345E0845-1346:2", 900, 1740, 525, 825, {}};

// The weekdays from `first` on trade up to the end of the month, but those in `off`. The night in front of the first
// one comes on Friday, the 4th.
struct Scene {
    const char* name;
    int first;
    std::vector<int> off;
    int saturday = 0;     // trades for the Monday behind it
    int entry = -1;       // which hours the run can be told for the first date
    bool early = false;   // the first night opens an hour early, as only the entry says
};
const std::vector<Scene> scenes{
    {"a Friday off ahead of a Saturday that trades", 7, {11}, 12},
    {"a week off ahead of a Saturday that trades", 7, {11, 14, 15, 16, 17, 18}, 19},
    {"a Saturday that trades ahead of a week with its Friday off", 7, {18}, 12},
    {"data from the night ahead of a day off on", 8, {7}, 0, 0},
    {"data from the night ahead of two days off on", 9, {7, 8}, 0, 1},
    {"data from an early night ahead of a day off on", 8, {7}, 0, 2, true}};
// Nobody tells the run of these. Tuesday's night is Thursday's or Friday's, and Friday's is Monday's with the Saturday.
const std::vector<Scene> in_the_week{{"a Wednesday off ahead of a Saturday that trades", 7, {9}, 12},
                                     {"a Wednesday and a Thursday off", 7, {9, 10}}};

struct Tape {
    std::vector<Bar> rows;
    std::vector<int> places;  // of the trading date of each row, counted from 1 January on
};
constexpr int first_place = 5;  // four weekdays lie ahead of the 7th

Tape tape_of(const Market& market, const Scene& scene) {
    Tape tape;
    int before = 4, place = first_place - 1;
    for (int date = scene.first; date <= 31; ++date) {
        const bool weekend = date % 7 == 5 || date % 7 == 6;
        if (weekend || std::find(scene.off.begin(), scene.off.end(), date) != scene.off.end()) continue;
        ++place;
        const auto trade = [&](int day, int from, int until) {
            for (int time = from; time < until; time += 60) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, at(day, time)});
                tape.places.push_back(place);
            }
        };
        // The night comes on the evening of the date before.
        trade(before, market.evening - (scene.early && date == scene.first ? 60 : 0), market.night_end);
        if (before < scene.saturday && scene.saturday < date) {
            trade(scene.saturday, market.opens, market.closes);
            trade(scene.saturday, market.evening, market.night_end);
        }
        trade(date, market.opens, market.closes);
        before = date;
    }
    return tape;
}

struct Request {
    const char* timeframe;
    int days;
    bool ahead;  // with lookahead
};
constexpr Request requests[]{{"D", 1, false}, {"2D", 2, false}, {"3D", 3, false}, {"5D", 5, false},
                             {"D", 1, true},  {"2D", 2, true},  {"3D", 3, true},  {"5D", 5, true}};
constexpr std::size_t asked = std::size(requests);

// What each row reads: with lookahead the last row of its period, else the last row of the last period that is over.
std::vector<double> expected(const Tape& tape, const Request& request) {
    const auto count = tape.rows.size();
    const auto period = [&](std::size_t row) { return (tape.places[row] - 1) / request.days; };
    std::vector<std::size_t> ends(count);
    for (std::size_t row = count; row-- > 0;)
        ends[row] = row + 1 < count && period(row) == period(row + 1) ? ends[row + 1] : row;
    std::vector<double> reads(count);
    double over = 0;
    for (std::size_t row = 0; row < count; ++row) {
        if (ends[row] == row) over = tape.rows[row].close;
        reads[row] = request.ahead ? tape.rows[ends[row]].close : over;
    }
    return reads;
}

// Reads each request twice: known before the run, and made while it runs. On a chart of pairs it only keeps the bars.
struct Script final : source::PineStrategyHost {
    const bool pairs;
    std::vector<std::vector<double>> reads;  // of each chart bar
    std::vector<Bar> chart;

    Script(const std::string& hours, bool of_pairs)
        : pairs(of_pairs), current_(asked), selected_(asked), made_(asked) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        if (!pairs) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked && !pairs; ++i)
            register_security_eval(static_cast<int>(i), requests[i].timeframe, input_tf_, requests[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto i = static_cast<std::size_t>(id);
        current_[i] = bar.close;
        if (current_request_delivery(id).eligible) selected_[i] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        chart.push_back(bar);
        if (pairs) return;
        auto read = current_;
        for (std::size_t i = 0; i < asked; ++i)
            if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                read[i] = selected_[i];
        if (cursors_.empty()) {
            cursors_.reserve(asked);
            for (const Request& request : requests)
                cursors_.push_back(make_runtime_security_cursor(request.timeframe, request.ahead, false, false));
        }
        RuntimeContextEvent event{};
        event.bar = bar;
        event.index = reads.size();
        event.frontier = event.index + 1;
        for (std::size_t i = 0; i < asked; ++i)
            cursors_[i].feed(event, [&](const Bar& value, bool) { made_[i] = value.close; }, [] {});
        read.insert(read.end(), made_.begin(), made_.end());
        reads.push_back(std::move(read));
    }

    std::vector<double> current_, selected_, made_;
    std::vector<source::PineRuntimeSecurityCursor> cursors_;
};

bool check(const Market& market, const Scene& scene, bool named, bool entry, bool days_off, bool pairs) {
    const auto tape = tape_of(market, scene);
    const auto& rows = tape.rows;
    const auto session = std::string(market.hours) + (named ? ":23456" : "");
    const auto name = session + ", " + scene.name + (entry ? ", the entry told" : "")
        + (days_off ? ", the days off told" : "") + (pairs ? ", a chart of pairs" : "");
    Script script(session, pairs);
    bool taken = true;
    if (entry) taken = script.add_session_correction(20300100 + scene.first, market.entries[scene.entry]);
    if (days_off)
        for (const int day : scene.off) taken = taken && script.add_session_holiday(20300100 + day);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", pairs ? "2D" : "60");
    // The last date has no end inside the data. What holds it isn't compared, and neither is what began before them.
    const int last = tape.places.back();
    const bool whole = pairs ? script.chart.size() >= static_cast<std::size_t>(last - first_place) / 2
                             : script.reads.size() == rows.size();
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty() || !whole) {
        std::cerr << "NOT COMPARED [" << name << "]: " << script.chart.size() << " chart bars and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    if (pairs) {
        std::size_t row = 0;
        for (int pair = first_place; pair + 1 < last; pair += 2) {
            const auto first = row;
            while (tape.places[row] <= pair + 1) ++row;
            const auto& bar = script.chart[static_cast<std::size_t>(pair - first_place) / 2];
            if (bar.open == rows[first].close && bar.close == rows[row - 1].close) continue;
            std::cerr << "FAIL [" << name << "] pair " << (pair - first_place) / 2 + 1 << ": expected rows "
                      << rows[first].close << " to " << rows[row - 1].close << ", got " << bar.open << " to "
                      << bar.close << '\n';
            ok = false;
        }
        return ok;
    }
    for (std::size_t i = 0; i < 2 * asked; ++i) {
        const Request& request = requests[i % asked];
        const auto want = expected(tape, request);
        std::size_t wrong = 0, at_row = 0;
        for (std::size_t row = 0; row < rows.size(); ++row) {
            // The last place ahead of its period, and the first one that it reads.
            const int before = (tape.places[row] - 1) / request.days * request.days;
            const int begins = before + 1 - (request.ahead ? 0 : request.days);
            if (begins < first_place || before + request.days >= last || script.reads[row][i] == want[row]) continue;
            if (!wrong++) at_row = row;
        }
        if (!wrong) continue;
        std::cerr << "FAIL [" << name << "] " << request.timeframe << (request.ahead ? ", lookahead" : "")
                  << (i < asked ? "" : ", made while it runs") << ": " << wrong << " rows, the first is row "
                  << at_row + 1 << ": expected " << want[at_row] << ", got " << script.reads[at_row][i] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : {markets[1], by_weekday})
        for (const Scene& scene : in_the_week)
            for (const bool pairs : {false, true}) ok &= check(market, scene, false, false, false, pairs);
    for (const Market& market : markets)
        for (const Scene& scene : scenes)
            for (const bool named : {false, true})
                for (const bool entry : {false, true})
                    for (const bool days_off : {false, true})
                        for (const bool pairs : {false, true}) {
                            // Without its entry nobody opens a night early.
                            if (entry ? scene.entry < 0 : scene.early) continue;
                            ok &= check(market, scene, named, entry, days_off, pairs);
                        }
    return ok ? 0 : 1;
}
