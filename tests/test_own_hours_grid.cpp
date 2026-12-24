#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A date with hours of its own counts its bars from its own opening and ends them by its
// own close, whether a call gives the run these hours or the hours text names the date.
// So do the charts that a run joins from shorter bars, requested bars, the series that a
// native program declares, and timeframe.change(). Trading on a day off in front of it is
// part of its day. Hours that let the last bar of a day trade longer do so on such a date,
// too. Bars that come behind its close, while the usual hours trade, go on with the count.
// The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 30 * minute;

// January 2001 in UTC: the 8th is a Monday.
constexpr Stamp at(int date, int hhmm) {
    return (native_calendar::native_civil_days(2001, 1, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// The first and the last bar of a stretch without a hole.
using Piece = std::pair<Stamp, Stamp>;

struct Row {
    const char* name;
    const char* usual;
    const char* own;                           // the hours of Monday the 8th
    std::vector<Piece> friday, monday;         // the bars of the 5th and of the 8th
    std::vector<Stamp> two_hours, four_hours;  // where Monday's bars of that length open
    int day_off = 0;                           // a date that the run lists as a day off

    // A native program's own bars and series count over a break.
    bool breaks() const { return std::string(own).find(',') != std::string::npos; }
};

const std::vector<Row> rows{
    {"a late opening", "0930-1600", "1100-1600",
     {{at(5, 930), at(5, 1530)}}, {{at(8, 1100), at(8, 1530)}},
     {at(8, 1100), at(8, 1300), at(8, 1500)}, {at(8, 1100), at(8, 1500)}},
    {"an early opening", "0930-1600", "0800-1600",
     {{at(5, 930), at(5, 1530)}}, {{at(8, 800), at(8, 1530)}},
     {at(8, 800), at(8, 1000), at(8, 1200), at(8, 1400)}, {at(8, 800), at(8, 1200)}},
    {"an early close", "0930-1600", "0930-1300",
     {{at(5, 930), at(5, 1530)}}, {{at(8, 930), at(8, 1230)}},
     {at(8, 930), at(8, 1130)}, {at(8, 930)}},
    {"a late evening", "1700-1600", "1900-1600",
     {{at(4, 1700), at(5, 1530)}}, {{at(7, 1900), at(8, 1530)}},
     {at(7, 1900), at(7, 2100), at(7, 2300), at(8, 100), at(8, 300), at(8, 500), at(8, 700), at(8, 900),
      at(8, 1100), at(8, 1300), at(8, 1500)},
     {at(7, 1900), at(7, 2300), at(8, 300), at(8, 700), at(8, 1100), at(8, 1500)}},
    {"an early evening", "1800-1600", "1700-1600",
     {{at(4, 1800), at(5, 1530)}}, {{at(7, 1700), at(8, 1530)}},
     {at(7, 1700), at(7, 1900), at(7, 2100), at(7, 2300), at(8, 100), at(8, 300), at(8, 500), at(8, 700),
      at(8, 900), at(8, 1100), at(8, 1300), at(8, 1500)},
     {at(7, 1700), at(7, 2100), at(8, 100), at(8, 500), at(8, 900), at(8, 1300)}},
    {"a late opening before a break", "0900-1130,1230-1500", "1000-1130,1230-1500",
     {{at(5, 900), at(5, 1100)}, {at(5, 1230), at(5, 1430)}},
     {{at(8, 1000), at(8, 1100)}, {at(8, 1230), at(8, 1430)}},
     {at(8, 1000), at(8, 1230), at(8, 1430)}, {at(8, 1000), at(8, 1230)}},
};

enum Program { Joined, Requested, Ahead, NativeJoined, Declared };
constexpr const char* program_names[]{"a joined chart", "requested bars", "requested bars with lookahead",
                                      "a native program's joined chart", "a declared series"};

struct Way {
    Program program;
    const char* frame;
    bool live;     // Friday is history, the other bars come one by one
    bool in_text;  // the hours text names the date
};

// The bars that a program was told, as numbers: the time, the first and the last input
// and how many inputs they hold. And what else it reads.
using Table = std::vector<std::vector<Stamp>>;

std::vector<Stamp> numbers(const Bar& bar) {
    return {bar.timestamp, static_cast<Stamp>(bar.open), static_cast<Stamp>(bar.close), static_cast<Stamp>(bar.volume)};
}

bool in_minutes(const std::string& frame) { return frame != "D" && frame != "W"; }

std::string hours_of(const Row& row, const Way& way) {
    const std::string usual = row.usual;
    return way.in_text ? usual + "#20010108/" + row.own + "#20010109/" + usual : usual;
}

class Script final : public source::PineStrategyHost {
public:
    Table bars, reads;

    Script(const Row& row, const Way& way) : way_(way) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours_of(row, way));
        set_syminfo_string("regular_hours", hours_of(row, way));
        if (row.day_off) add_session_holiday(row.day_off);
        if (!way.in_text) add_session_correction(20010108, row.own);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (way_.program != Joined) register_security_eval(0, way_.frame, input_tf_, way_.program == Ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete && way_.program != Ahead) return;
        // With lookahead a bar is told again while it forms.
        if (!bars.empty() && bars.back()[0] == bar.timestamp) bars.pop_back();
        bars.push_back(numbers(bar));
    }
    void on_source_bar(const Bar& bar) override {
        if (way_.program == Joined) bars.push_back(numbers(bar));
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto time = bar.timestamp;
        // The word for the chart's own hours counts minutes as a call without hours does.
        const char* word = in_minutes(way_.frame) ? "regular" : "";
        reads.push_back({time, static_cast<Stamp>(bars.size()),
                         before_ && tf_change(before_, time, way_.frame, zone, hours),
                         pine_time(time, way_.frame, "", "", chart, zone, hours),
                         pine_time_close(time, way_.frame, "", "", chart, zone, hours),
                         pine_time(time, way_.frame, word, "", chart, zone, hours),
                         pine_time_close(time, way_.frame, word, "", chart, zone, hours)});
        before_ = time;
    }

    const Way way_;
    Stamp before_ = 0;
};

class Native final : public NativeStrategyHost {
public:
    Table bars, reads;

    explicit Native(const Way& way) : way_(way) {}

private:
    void on_native_bar(const Bar& bar, const NativeDecisionContext& context) override {
        if (way_.program == NativeJoined) take(bar, context.script_interval, 0);
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& context) override {
        take(bar, context.interval, context.delivered_at_ms);
    }
    void take(const Bar& bar, const native_calendar::NativeInterval& interval, Stamp told) {
        bars.push_back(numbers(bar));
        reads.push_back({bar.timestamp, interval.open_ms, interval.last_traded_close_ms, interval.next_input_open_ms,
                         told});
    }

    const Way way_;
};

NativeRunSpec spec_of(const Row& row, const Way& way) {
    NativeRunSpec spec;
    spec.identity = {"own-hours-grid", 1};
    spec.input_tf = "30";
    spec.script_tf = way.program == NativeJoined ? way.frame : "30";
    spec.ticker = "OWN";
    spec.tickerid = "TEST:OWN";
    spec.type = "stock";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "a market with a date of its own hours";
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = hours_of(row, way);
    if (row.day_off) spec.session_holidays.push_back(row.day_off);
    if (!way.in_text) spec.session_corrections.emplace_back(20010108, row.own);
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    if (way.program == Declared) {
        NativeTimeframeSubscription series;
        series.tf = way.frame;
        spec.subscriptions.push_back(series);
    }
    return spec;
}

struct Told {
    Table bars, reads;
    std::string error;  // why the run ended early
};

template <class Host>
Told play(Host& host, const std::vector<Bar>& bars, std::size_t history, const Way& way) {
    const std::string chart = way.program == Joined || way.program == NativeJoined ? way.frame : "30";
    bool ok = true;
    if (way.live) {
        ok = host.stream_begin(bars.data(), static_cast<int>(history), "30", chart);
        for (auto i = history; ok && i < bars.size(); ++i) ok = host.stream_push_bar(bars[i]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "30", chart);
    }
    return {host.bars, host.reads, ok && host.last_error().empty() ? "" : "stopped: " + host.last_error()};
}

Told play(const Row& row, const std::vector<Bar>& bars, std::size_t history, const Way& way) {
    if (way.program < NativeJoined) {
        Script host(row, way);
        return play(host, bars, history, way);
    }
    Native host(way);
    if (host.configure_native(spec_of(row, way)).status != NativeSetupStatus::Applied)
        return {{}, {}, "not configured: " + host.last_error()};
    return play(host, bars, history, way);
}

std::string written(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto clock = ms % kMsPerDay / minute;
    const auto two = [](Stamp n) { return (n < 10 ? "0" : "") + std::to_string(n); };
    return two(ms / kMsPerDay - native_calendar::native_civil_days(2001, 1, 1) + 1) + ". " + two(clock / 60) + ":"
        + two(clock % 60);
}

std::string written(const std::vector<Stamp>& row) {
    std::string text;
    for (const auto value : row)
        text += (text.empty() ? "" : ", ") + (value > at(1, 0) || is_na(value) ? written(value) : std::to_string(value));
    return text.empty() ? "nothing" : text;
}

// One line for the first difference.
bool same(const std::string& where, const char* what, const Table& got, const Table& want) {
    for (std::size_t i = 0; i < got.size() || i < want.size(); ++i) {
        const auto one = i < got.size() ? got[i] : std::vector<Stamp>{};
        const auto other = i < want.size() ? want[i] : std::vector<Stamp>{};
        if (one == other) continue;
        std::cerr << "FAIL " << where << ", " << what << ' ' << i << ": expected " << written(other)
                  << " as with the date in the text, got " << written(one) << '\n';
        return false;
    }
    return true;
}

bool check(const Row& row, const std::vector<Bar>& bars, std::size_t history, Way way) {
    const auto where = std::string(row.name) + ", " + program_names[way.program] + " of " + way.frame
        + (way.live ? ", live" : ", all bars at once");
    const auto call = play(row, bars, history, way);
    way.in_text = true;
    const auto text = play(row, bars, history, way);
    if (!call.error.empty() || !text.error.empty() || text.bars.empty()) {
        std::cerr << "NOT COMPARED " << where << ": by a call '" << call.error << "', in the text '" << text.error << "'\n";
        return false;
    }
    const bool ok = same(where, "bar", call.bars, text.bars) && same(where, "reading", call.reads, text.reads);

    // The text is no better witness than the call where both are wrong.
    const bool minutes = in_minutes(way.frame);
    if (minutes && way.program >= NativeJoined && row.breaks()) return ok;
    auto opens = way.frame == std::string("120") ? row.two_hours : row.four_hours;
    if (!minutes) opens = {row.monday.front().first};
    std::vector<Stamp> monday;
    for (const auto& bar : text.bars)
        if (row.monday.front().first <= bar[0] && bar[0] <= row.monday.back().second) monday.push_back(bar[0]);
    if (monday == opens) return ok;
    std::cerr << "FAIL " << where << ", the date in the text: expected Monday's bars at " << written(opens)
              << "; got " << written(monday) << '\n';
    return false;
}

void append(std::vector<Bar>& bars, const std::vector<Piece>& day, int days_later) {
    for (const auto& piece : day)
        for (auto time = piece.first; time <= piece.second; time += step) {
            // A flat bar of volume 1. Its price is its number, from 1 on.
            const auto price = static_cast<double>(bars.size() + 1);
            bars.push_back({price, price, price, price, 1, time + days_later * kMsPerDay});
        }
}

bool check(const Row& row) {
    std::vector<Bar> bars;
    append(bars, row.friday, 0);
    const auto history = bars.size();
    append(bars, row.monday, 0);
    // The rest of the week and the next Monday.
    for (const int days_later : {4, 5, 6, 7, 10}) append(bars, row.friday, days_later);

    bool ok = true;
    for (const auto program : {Joined, Requested, Ahead, NativeJoined, Declared})
        for (const char* frame : {"120", "240", "D", "W"})
            for (const bool live : {false, true}) ok &= check(row, bars, history, {program, frame, live, false});
    return ok;
}

// Trading on a day off belongs to the next trading date. Where that one has hours of its own,
// one daily bar holds both, in the series of a native program as in a script's request.
bool behind_a_day_off(Program program, bool live) {
    const Row row{"behind a day off that trades", "2100-2300,0900-1130,1330-1500", "0900-1130",
                  {{at(4, 2100), at(4, 2230)}, {at(5, 900), at(5, 1100)}, {at(5, 1330), at(5, 1430)}},
                  {{at(8, 900), at(8, 1100)}}, {}, {}, 20010105};
    std::vector<Bar> bars;
    append(bars, row.friday, 0);
    const auto history = bars.size();
    append(bars, row.monday, 0);
    // It holds all inputs so far. Tuesday's come behind it.
    const auto count = static_cast<Stamp>(bars.size());
    const std::vector<Stamp> want{row.friday.front().first, 1, count, count};
    append(bars, row.friday, 4);

    const auto told = play(row, bars, history, {program, "D", live, false});
    const auto got = told.bars.empty() ? std::vector<Stamp>{} : told.bars.front();
    if (told.error.empty() && got == want) return true;
    std::cerr << "FAIL " << row.name << ", " << program_names[program] << " of D"
              << (live ? ", live" : ", all bars at once") << ": expected Monday's bar as " << written(want) << "; got "
              << written(got) << ' ' << told.error << '\n';
    return false;
}

// The part behind the E lets the last bar of a day trade a minute longer. Tuesday the 9th is
// off, and Wednesday's own text has its night on Monday and the same day part as any other.
class ClosingMinute final : public source::PineStrategyHost {
public:
    // What each bar of Wednesday and of Thursday reads, in Wednesday's times: its opening and
    // its close, the close of its hour and of its day, whether it is the last one, and the
    // requested hour that it shows.
    Table wednesday, thursday;

    ClosingMinute() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session("1500F-0500,0845-1345E0845-1346:3456|1500F3-0500F2,0845-1345E0845-1346:2");
        add_session_holiday(20010109);
        add_session_correction(20010110, "1500F2-0500F,0845-1345E0845-1346");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) requested_ = {bar.timestamp, time_close()};
    }
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto time = bar.timestamp;
        // The first requested hour of a day part is whole with the bar of 09:30.
        for (const int days_later : {0, 1}) {
            const auto shift = days_later * kMsPerDay;
            if (time < at(10, 930) + shift || time > at(10, 1330) + shift) continue;
            (days_later ? thursday : wednesday).push_back(
                {time - shift, time_close() - shift, pine_time_close(time, "60", "", "", "15", zone, hours) - shift,
                 pine_time_close(time, "D", "", "", "15", zone, hours) - shift, bool(session_islastbar_),
                 requested_.first - shift, requested_.second - shift});
        }
    }

    std::pair<Stamp, Stamp> requested_{};
};

bool closing_minute(bool live) {
    const std::string where = live ? "the closing minute, live" : "the closing minute, all bars at once";
    std::vector<Bar> bars;
    const auto add = [&](Stamp from, Stamp until) {
        for (auto time = from; time < until; time += 15 * minute) bars.push_back({10, 10, 10, 10, 1, time});
    };
    add(at(8, 845), at(8, 1345));
    const auto history = bars.size();
    add(at(8, 1500), at(9, 500));
    for (const int date : {10, 11, 12}) {
        add(at(date, 845), at(date, 1345));
        add(at(date, 1500), at(date + 1, 500));
    }

    ClosingMinute host;
    bool ok = true;
    if (live) {
        ok = host.stream_begin(bars.data(), static_cast<int>(history), "15", "15");
        for (auto i = history; ok && i < bars.size(); ++i) ok = host.stream_push_bar(bars[i]);
        ok = ok && host.stream_end(false);
    } else {
        host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    }
    if (!ok || !host.last_error().empty() || host.wednesday.empty()) {
        std::cerr << "NOT COMPARED " << where << ": stopped: " << host.last_error() << '\n';
        return false;
    }
    const auto last = host.wednesday.back()[1];
    if (last != at(10, 1346)) {
        std::cerr << "FAIL " << where << ": expected Wednesday's last bar to close at 10. 13:46, got " << written(last)
                  << '\n';
        ok = false;
    }
    for (std::size_t i = 0; i < host.wednesday.size() || i < host.thursday.size(); ++i) {
        const auto got = i < host.wednesday.size() ? host.wednesday[i] : std::vector<Stamp>{};
        const auto want = i < host.thursday.size() ? host.thursday[i] : std::vector<Stamp>{};
        if (got == want) continue;
        std::cerr << "FAIL " << where << ", bar " << i << ": expected " << written(want)
                  << " as on Thursday, got " << written(got) << '\n';
        return false;
    }
    return ok;
}

// A chart of hours. Monday the 8th trades from 10:00 to 13:00, and its bars go on until 16:00.
class LateBars final : public source::PineStrategyHost {
public:
    Table bars, reads;  // Monday's openings, and time_close with and without the chart's timeframe

    LateBars() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        add_session_correction(20010108, "1000-1300");
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        if (time < at(8, 0) || time >= at(9, 0)) return;
        const auto& chart = session_timeframe();
        bars.push_back({time});
        reads.push_back({time_close(),
                         pine_time_close(time, chart, "", "", chart, syminfo_.timezone, syminfo_.session)});
    }
};

// Each bar closes where the next one opens, also behind the date's own close.
bool late_bars(bool live) {
    std::vector<Bar> bars;
    append(bars, {{at(5, 930), at(5, 1530)}}, 0);
    const auto history = bars.size();
    append(bars, {{at(8, 1000), at(8, 1530)}}, 0);
    append(bars, {{at(9, 930), at(9, 1530)}}, 0);

    LateBars host;
    const auto told = play(host, bars, history, {Joined, "60", live, false});
    bool ok = told.error.empty() && told.bars.size() == 6;
    for (int i = 0; ok && i < 6; ++i) {
        const auto opens = at(8, 1000 + 100 * i), closes = opens + 60 * minute;
        ok = told.bars[i] == std::vector<Stamp>{opens} && told.reads[i] == std::vector<Stamp>{closes, closes};
        if (!ok) std::cerr << "FAIL behind the own close" << (live ? ", live" : "") << ": expected a bar from "
                           << written(opens) << " to " << written(closes) << ", got one at " << written(told.bars[i])
                           << " that closes at " << written(told.reads[i]) << '\n';
    }
    if (!told.error.empty() || told.bars.size() != 6)
        std::cerr << "NOT COMPARED behind the own close" << (live ? ", live" : "") << ": expected six bars, got "
                  << told.bars.size() << ' ' << told.error << '\n';
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    for (const auto program : {Joined, Requested, NativeJoined, Declared})
        for (const bool live : {false, true}) ok &= behind_a_day_off(program, live);
    for (const bool live : {false, true}) ok &= closing_minute(live);
    for (const bool live : {false, true}) ok &= late_bars(live);
    return ok ? 0 : 1;
}
