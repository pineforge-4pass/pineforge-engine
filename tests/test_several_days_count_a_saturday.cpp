#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Several days, such as "2D", count the trading dates that "D" has. With a night in front of the day, as in
// 1700-0100,0900-1500, a Saturday that trades in front of a Monday off is one of them: "If Monday is off, by the rows
// or by the run's days off, the Saturday's bars are a `D` of their own, and the evening behind them is Tuesday's"
// (docs/pages/mtf.md). So a run that was told of the day off alone says for "D", "2D", "3D" and "5D" the same as one
// that was told of the Saturday, too, with lookahead and without it, whether the script's text names the request or
// the script makes it while it runs. The bars of a chart of "2D" are these pairs. Otherwise the pair of Friday and
// the Saturday holds Tuesday, and with lookahead Friday shows Tuesday's price.
//
// A live run counts Friday's evening for Tuesday until the first row by day on the Saturday. The bar that this
// evening opened or went on with is the Saturday's from then on, so nothing changes that was out before.
//
// Two weekends beside these stay as they are. A Saturday whose Monday trades is Monday's, as recorded on TradingView.
// And where Friday's evening trades in front of a Monday off, but nobody on the Saturday by day, the evening is
// Tuesday's, and the Saturday is no date.
//
// The exchange's own days can lie beside the run: "without a bar for that date Monday's bar holds it, and with one
// the date is a day of its own" (the same page). With Monday off that bar is Tuesday's, and several days count so.
//
// The dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
// A time of a day, counted from 1 January 2030, in minutes. That one is a Tuesday, and the 7th a Monday.
constexpr Stamp at(int day, int minutes) {
    return ((native_calendar::native_civil_days(2030, 1, 1) + day - 1) * 1440 + minutes) * minute;
}

struct Market {
    const char* hours;
    int evening, night_end, opens, closes;  // in minutes of the date on which each part opens
};
constexpr Market markets[]{{"1700-0100,0900-1500", 1020, 1500, 540, 900},
                           {"1500-0500,0845-1345", 900, 1740, 525, 825}};

// The trading dates, from 7 January to 13 February. The four weekdays ahead of them count as well. The Saturdays are
// 19 and 26 January, and the run is told that the Mondays behind them are off, and so is 4 February.
constexpr int dates[]{7,  8,  9,  10, 11, 14, 15, 16, 17, 18, 19, 22, 23, 24,
                      25, 26, 29, 30, 31, 32, 36, 37, 38, 39, 42, 43, 44};
constexpr std::int32_t saturdays[]{20300119, 20300126}, days_off[]{20300121, 20300128, 20300204};
constexpr int joined_saturday = 12;      // its Monday trades
constexpr int warmup_ends_behind = 17;   // the last date that a live run begins with
constexpr int compared_from = 11;        // the place of the first date whose requests began inside the data

struct Tape {
    std::vector<Bar> rows;
    std::vector<int> places;  // of the trading date of each row, counted from 1 January on
    std::vector<Bar> days;    // the exchange's own bars
    std::size_t known = 0;    // how many rows a live run begins with
};

enum class File { none, at_openings, at_midnights, without_saturdays };
constexpr const char* files[]{"", ", the exchange's days beside it", ", the exchange's days at midnight beside it",
                              ", the exchange's days without a bar for the Saturday"};

Tape tape_of(const Market& market, File file) {
    Tape tape;
    int before = 4, place = 4;
    for (const int date : dates) {
        const bool goes_on = file == File::without_saturdays && (before == 19 || before == 26);
        if (!goes_on) ++place;
        const auto first = tape.rows.size();
        const auto trade = [&](int day, int from, int until) {
            for (int time = from; time < until; time += 60) {
                const auto price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, at(day, time)});
                tape.places.push_back(place);
            }
        };
        // The night comes on the evening of the date before.
        trade(before, market.evening, market.night_end);
        if (date == 14) {
            trade(joined_saturday, market.opens, market.closes);
            trade(joined_saturday, market.evening, market.night_end);
        }
        trade(date, market.opens, market.closes);
        const auto price = static_cast<double>(first + 1);
        const auto stamp = file == File::at_midnights ? at(date, 0) : tape.rows[first].timestamp;
        if (!goes_on) tape.days.push_back({price, price, price, price, 0, stamp});
        auto& day = tape.days.back();
        day.high = day.close = tape.rows.back().close;
        day.volume += static_cast<double>(tape.rows.size() - first);
        if (date == warmup_ends_behind) tape.known = tape.rows.size();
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

// What each row reads: with lookahead the last row of its period, or the newest one that is known, else the last row
// of the last period that is over.
std::vector<double> expected(const Tape& tape, const Request& request, std::size_t known) {
    const auto count = tape.rows.size();
    const auto period = [&](std::size_t row) { return (tape.places[row] - 1) / request.days; };
    std::vector<std::size_t> ends(count);
    for (std::size_t row = count; row-- > 0;)
        ends[row] = row + 1 < count && period(row) == period(row + 1) ? ends[row + 1] : row;
    std::vector<double> reads(count);
    double over = 0;
    for (std::size_t row = 0; row < count; ++row) {
        if (ends[row] == row) over = tape.rows[row].close;
        reads[row] = request.ahead ? tape.rows[std::min(ends[row], std::max(known - 1, row))].close : over;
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

enum class Play { history, live, chart_of_pairs };

bool check(const Market& market, bool named, bool told, Play play, File file = File::none) {
    const auto tape = tape_of(market, file);
    const auto& rows = tape.rows;
    const std::string hours = market.hours, session = hours + (named ? ":23456" : "");
    const bool pairs = play == Play::chart_of_pairs, live = play == Play::live;
    const auto name = session + (told ? ", the Saturday told" : ", the day off alone told") + (live ? ", live" : "")
        + (pairs ? ", a chart of pairs" : "") + files[static_cast<int>(file)];
    Script script(session, pairs);
    bool taken = true;
    for (const auto date : days_off) taken = taken && script.add_session_holiday(date);
    for (const auto date : saturdays) taken = taken && (!told || script.add_session_correction(date, market.hours));
    if (file != File::none)
        taken = taken && script.set_native_security_feed("D", tape.days.data(), static_cast<int>(tape.days.size()));
    if (taken && live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(tape.known), "60", "60");
        for (auto i = tape.known; taken && i < rows.size(); ++i)
            taken = script.stream_advance_time(rows[i].timestamp) && script.stream_push_bar(rows[i]);
    } else if (taken) {
        script.run(rows.data(), static_cast<int>(rows.size()), "60", pairs ? "2D" : "60");
    }
    // The last date has no end inside the data. What holds it isn't compared.
    const int last = tape.places.back();
    const bool whole = pairs ? script.chart.size() >= static_cast<std::size_t>(last - 5) / 2
                             : script.reads.size() == rows.size();
    if (!taken || script.last_run_status() != 0 || !script.last_error().empty() || !whole) {
        std::cerr << "NOT COMPARED [" << name << "]: " << script.chart.size() << " chart bars and '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    if (pairs) {
        std::size_t row = 0;
        for (int pair = 5; pair + 1 < last; pair += 2) {
            const auto first = row;
            while (tape.places[row] <= pair + 1) ++row;
            const auto& bar = script.chart[static_cast<std::size_t>(pair - 5) / 2];
            if (bar.open == rows[first].close && bar.close == rows[row - 1].close) continue;
            std::cerr << "FAIL [" << name << "] pair " << (pair - 3) / 2 << ": expected rows " << rows[first].close
                      << " to " << rows[row - 1].close << ", got " << bar.open << " to " << bar.close << '\n';
            ok = false;
        }
        return ok;
    }
    for (std::size_t i = 0; i < 2 * asked; ++i) {
        const Request& request = requests[i % asked];
        const auto want = expected(tape, request, live ? tape.known : rows.size());
        std::size_t wrong = 0, at_row = 0;
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const int place = tape.places[row], ends = (place - 1) / request.days * request.days + request.days;
            if (place < compared_from || ends >= last || script.reads[row][i] == want[row]) continue;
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
    for (const Market& market : markets)
        for (const bool named : {false, true}) {
            for (const bool told : {true, false}) {
                ok &= check(market, named, told, Play::history);
                ok &= check(market, named, told, Play::chart_of_pairs);
                // A stream takes a weekend's bars where the hours name no days (docs/pages/native-engine.md).
                if (!named) ok &= check(market, named, told, Play::live);
            }
            for (const File file : {File::at_openings, File::at_midnights, File::without_saturdays})
                ok &= check(market, named, false, Play::history, file);
        }
    return ok ? 0 : 1;
}
