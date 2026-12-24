#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A market can trade on a date that its hours leave out, such as a Saturday, and nobody has told the run
// of it. "Its trading ends at the close that the hours have on any other date" (docs/pages/lifecycle.md). So
// where a run's rows end with that close, its last chart bar is calculated as on a Friday, and a requested day
// shows the Saturday on it: over history, and in a live run, whose bar comes once, at that close. "If its rows
// end earlier, the bar of that day waits for a row of a later date." A live row behind the close is refused, as
// on any other day, and a trade there only tells the time. With a night apart from the day the Saturday goes on
// into Monday's day (docs/pages/mtf.md): recorded on TradingView, one daily bar runs from Friday's evening to
// Monday's close. So no day is over with its rows there. The dates, the hours and the prices are made up: a
// row trades at its number. So are the rows by day of a Saturday behind such a night: within the day
// TradingView has no bar there, and Monday's date is the only one that fits those on both sides.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr int thursday = 10, saturday = 12, monday = 14;  // of January 2030

constexpr Stamp at(int date, int minutes) {
    return 1'893'456'000'000 + ((date - 1) * Stamp{1440} + minutes) * minute;
}

struct Market {
    std::string hours;
    std::vector<std::pair<int, int>> parts;  // of a date, in minutes from its midnight on
    int step;                                // minutes of a row
    std::string chart;
    int width;                               // minutes of a chart bar, or 0 for a day
    bool live;                               // hours that name their days take no live row on the Saturday
    bool goes_on = false;                    // the Saturday goes on into Monday's day
};

// A chart bar: when it opens, its last row, and what the requested days show on it.
struct Line {
    Stamp opens;
    double close, written, made;
};

struct Tape {
    std::vector<Bar> rows;
    std::vector<Line> lines;  // the chart bars that are over with the last row
    std::size_t before = 0;   // the rows ahead of the Saturday
};

Tape tape_of(const Market& market, bool whole) {
    Tape tape;
    double day = none;  // the last row of the newest day that is over
    for (int date = thursday; date <= saturday; ++date) {
        const bool cut = date == saturday && !whole, over = !cut && !(date == saturday && market.goes_on);
        if (date == saturday) tape.before = tape.rows.size();
        const int last = market.parts.back().second - market.step;
        std::vector<Line> lines;
        double price = none;
        for (const auto& [from, until] : market.parts)
            for (int now = from; now < until; now += market.step) {
                if (cut && now == last) continue;
                price = static_cast<double>(tape.rows.size() + 1);
                tape.rows.push_back({price, price, price, price, 1, at(date, now)});
                const auto opens = at(date, market.width ? now - (now - from) % market.width
                                                         : market.parts.front().first);
                if (lines.empty() || lines.back().opens != opens) lines.push_back({opens, none, day, day});
                lines.back().close = price;
            }
        if (over) lines.back().written = lines.back().made = day = price;
        else if (!market.width) lines.pop_back();
        tape.lines.insert(tape.lines.end(), lines.begin(), lines.end());
    }
    return tape;
}

// A request of a day, written in the script and made while it runs.
class Reader final : public source::PineStrategyHost {
public:
    std::vector<Line> lines;

    explicit Reader(const Market& market) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    double written_ = none, made_ = none;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;
    std::uint64_t fed_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) written_ = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        if (!cursor_) cursor_.emplace(make_runtime_security_cursor("1D", false, false, false));
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            cursor_->feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                          [&](const Bar& day, bool complete) { if (complete) made_ = day.close; }, [] {});
        lines.push_back({bar.timestamp, bar.close, written_, made_});
    }
};

bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }
bool same(const Line& a, const Line& b) {
    return a.opens == b.opens && same(a.close, b.close) && same(a.written, b.written) && same(a.made, b.made);
}

std::string text(const std::vector<Line>& lines, std::size_t place) {
    if (place >= lines.size()) return "no bar";
    const auto& line = lines[place];
    const auto minutes = (line.opens - at(1, 0)) / minute;
    return "the bar of January " + std::to_string(minutes / 1440 + 1) + " at minute " + std::to_string(minutes % 1440)
        + " with the row " + std::to_string(line.close) + ", day " + std::to_string(line.written)
        + ", and made during the run " + std::to_string(line.made);
}

bool compare(const std::string& name, const std::vector<Line>& got, const std::vector<Line>& expected) {
    std::size_t place = 0;
    while (place < got.size() && place < expected.size() && same(got[place], expected[place])) ++place;
    if (place == got.size() && place == expected.size()) return true;
    std::cerr << "FAIL " << name << ": expected " << text(expected, place) << ", got " << text(got, place) << '\n';
    return false;
}

enum Way { over_history, bar_by_bar, trade_by_trade, behind_it, ways };
constexpr const char* way_names[]{"over history", "live, bar by bar", "live, trade by trade",
                                  "live, behind a history with the Saturday"};

bool check(const Market& market, bool whole, Way way) {
    const auto name = "[" + market.hours + "] chart " + market.chart + ", " + way_names[way]
        + (whole ? "" : ", without the Saturday's last row");
    const auto tape = tape_of(market, whole);
    const auto input = std::to_string(market.step);
    Reader reader(market);
    if (way == over_history) {
        reader.run(tape.rows.data(), static_cast<int>(tape.rows.size()), input, market.chart);
        if (reader.last_run_status() == 0 && reader.last_error().empty())
            return compare(name, reader.lines, tape.lines);
        std::cerr << "NOT COMPARED " << name << ": '" << reader.last_error() << "'\n";
        return false;
    }

    std::uint64_t trades = 0;
    const auto push = [&](const Bar& row) {
        return way == trade_by_trade ? reader.stream_push_tick({row.timestamp, ++trades, row.close, 1})
                                     : reader.stream_push_bar(row);
    };
    const auto known = way == behind_it ? tape.rows.size() : tape.before;
    bool taken = reader.stream_begin(tape.rows.data(), static_cast<int>(known), input, market.chart);
    for (auto i = known; taken && i < tape.rows.size(); ++i) taken = push(tape.rows[i]);
    if (taken && way == trade_by_trade)
        taken = reader.stream_advance_time(tape.rows.back().timestamp + market.step * minute);
    if (!taken) {
        std::cerr << "NOT COMPARED " << name << ": '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = compare(name, reader.lines, tape.lines);

    // A row at the close itself would be a print. The trade comes a minute later.
    if (whole) {
        const auto close = at(saturday, market.parts.back().second);
        const bool late = push({1, 1, 1, 1, 1, way == trade_by_trade ? close + minute : close});
        if (late != (way == trade_by_trade)) {
            std::cerr << "FAIL " << name << ": expected a late " << (late ? "row to be refused" : "trade to be taken")
                      << ", got '" << reader.last_error() << "'\n";
            ok = false;
        }
    }
    // Monday's first row opens no other bar of the Saturday. One that has waited comes now.
    auto expected = tape.lines;
    if (!whole && !market.width) {
        const auto newest = tape.rows.back().close;
        expected.push_back({at(saturday, market.parts.front().first), newest, newest, newest});
    }
    if (!push({1, 1, 1, 1, 1, at(monday, market.parts.front().first)})) {
        std::cerr << "NOT COMPARED " << name << ", on Monday: '" << reader.last_error() << "'\n";
        return false;
    }
    return compare(name + ", on Monday", reader.lines, expected) && ok;
}
}  // namespace

int main() {
    const std::vector<Market> markets{
        {"0930-1600", {{570, 960}}, 30, "1D", 0, true},
        {"0930-1600:23456", {{570, 960}}, 30, "1D", 0, false},
        {"0930-1600", {{570, 960}}, 30, "60", 60, true},
        {"0930-1600:23456", {{570, 960}}, 30, "60", 60, false},
        {"0900-1130,1230-1500", {{540, 690}, {750, 900}}, 30, "1D", 0, true},
        {"1700-1600", {{-420, 960}}, 60, "1D", 0, true},
        {"1700-1600:23456", {{-420, 960}}, 60, "1D", 0, false},
        // expectation corrected: a bar that ends with the Saturday's day part -> no bar yet, because one bar from
        // Friday's evening to Monday's close is recorded.
        {"1500-0500,0845-1345", {{-540, 300}, {525, 825}}, 15, "1D", 0, false, true},
    };
    bool ok = true;
    for (const auto& market : markets)
        for (const bool whole : {true, false})
            for (int way = over_history; way < (market.live ? ways : bar_by_bar); ++way)
                ok = check(market, whole, static_cast<Way>(way)) && ok;
    return ok ? 0 : 1;
}
