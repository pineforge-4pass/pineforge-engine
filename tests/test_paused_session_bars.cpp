#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>
#include "native_current_fixture.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
namespace nc = pineforge::native_calendar;
using Time = std::int64_t;
constexpr Time minute = 60'000;
constexpr Time day = 1440 * minute;
constexpr Time stamp(int hhmm) {
    return 5 * day + (hhmm / 100 * 60 + hhmm % 100) * minute;
}

constexpr auto paused = "0930-1130E0925-1131S1300-1500E1300-1501";
constexpr auto restart = "0930-1130E0925-1131,1300-1500E1300-1501";
constexpr auto continuous = "0930-1500E0925-1501";
constexpr auto counted = "0900-1130E0900-1137U1230-1531";

struct Cell {
    Time open, end;
};
using Cells = std::vector<Cell>;

// S counts only trading minutes. A full bar stops at the break; an unfinished
// bar keeps its morning open and takes its remaining minutes after the break.
// Recorded on TradingView on 23 December 2026: charts of 15, 45, 60 and 90
// minutes, and time(), time_close() and requests of 45, 60, 90, 120, 180 and 240.
const Cells width45{{stamp(930), stamp(1015)}, {stamp(1015), stamp(1100)},
                    {stamp(1100), stamp(1315)}, {stamp(1315), stamp(1400)},
                    {stamp(1400), stamp(1445)}, {stamp(1445), stamp(1501)}};
const Cells width75{{stamp(930), stamp(1045)}, {stamp(1045), stamp(1330)},
                    {stamp(1330), stamp(1445)}, {stamp(1445), stamp(1501)}};
const Cells width90{{stamp(930), stamp(1100)}, {stamp(1100), stamp(1400)},
                    {stamp(1400), stamp(1501)}};
const Cells width180{{stamp(930), stamp(1400)}, {stamp(1400), stamp(1501)}};
const Cells width240{{stamp(930), stamp(1501)}};

// A comma starts a fresh count. The extra minute extends the last bar only.
Cells controls(int width, bool split) {
    Cells result;
    const auto window = [&](Time first, Time end) {
        for (Time t = first; t < end; t += width * minute) {
            const Time next = t + width * minute;
            result.push_back({t, next < end ? next : end + minute});
        }
    };
    if (split) {
        window(stamp(930), stamp(1130));
        window(stamp(1300), stamp(1500));
    } else {
        window(stamp(930), stamp(1500));
    }
    return result;
}

bool grid(const char* hours, int width, const Cells& cells) {
    const auto tf = std::to_string(width);
    const auto calendar = nc::parse_session(hours, "UTC", nc::as_written);
    const auto frame = nc::parse_timeframe(tf);
    if (!calendar || !frame) {
        std::cerr << "NOT COMPARED " << hours << ' ' << tf << " expected calendar/frame 1/1 got "
                  << bool(calendar) << '/' << bool(frame) << '\n';
        return false;
    }
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const auto [open, end] = cells[i];
        const auto next = i + 1 < cells.size() ? cells[i + 1].open : stamp(930) + day;
        for (Time t = open; t < end && t < stamp(1500); t += 5 * minute) {
            if (std::string_view(hours) != continuous && t >= stamp(1130) && t < stamp(1300)) continue;
            const auto interval = nc::interval_containing(*calendar, *frame, t);
            const auto key = nc::period_key(*calendar, *frame, t);
            if (!interval || !key) {
                std::cerr << "NOT COMPARED " << hours << ' ' << tf << " at " << t
                          << " expected interval/key 1/1 got " << bool(interval) << '/' << bool(key) << '\n';
                return false;
            }
            const Time start = session_intraday_bucket_open_ms(t, width * 60, "UTC", hours);
            const Time finish = session_intraday_bucket_end_ms(t, width * 60, "UTC", hours);
            const Time read = timeframe_time_close(t, tf, "", "", "5", "UTC", hours);
            if (start == open && finish == end && read == end && *key == open
                && interval->open_ms == open && interval->last_traded_close_ms == end
                && interval->next_period_open_ms == end && interval->next_input_open_ms == next) continue;
            std::cerr << "FAIL " << hours << ' ' << tf << " at " << t << " expected "
                      << open << '-' << end << " next " << next << " got grid " << start << '-'
                      << finish << " time_close " << read << " key " << *key << " interval "
                      << interval->open_ms << '-' << interval->last_traded_close_ms << " next "
                      << interval->next_period_open_ms << '/' << interval->next_input_open_ms << '\n';
            return false;
        }
    }
    return true;
}

std::vector<Bar> inputs(int width, bool split) {
    std::vector<Bar> bars;
    for (const auto& child : controls(width, split)) {
        const double price = 100.0 + bars.size();
        bars.push_back({price, price, price, price, 1, child.open});
    }
    return bars;
}

struct Chart final : source::PineStrategyHost {
    struct Read {
        Time open, end, previous, next, projected_end;
    };
    std::vector<Read> reads;
    int announced = 0;
    void on_source_bar(const Bar& bar) override {
        if (reads.empty()) announced = pine_last_bar_index() + 1;
        const auto offset = [&](int back, bool close) {
            return pine_time_offset(bar.timestamp, 0, "", "", "", back, close);
        };
        reads.push_back({bar.timestamp, time_close(), offset(1, false), offset(-1, false),
                         offset(0, true)});
    }
};

bool chart(const char* hours, int width, const Cells& cells) {
    const auto tf = std::to_string(width);
    Chart host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    if (!host.set_symbol_calendar({{stamp(930), stamp(1501)}})) {
        std::cerr << "NOT COMPARED " << hours << ' ' << tf << " expected one listed day got none\n";
        return false;
    }
    const auto bars = inputs(15, std::string_view(hours) != continuous);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", tf);
    if (!host.last_error().empty() || host.reads.size() != cells.size()) {
        std::cerr << "NOT COMPARED " << hours << ' ' << tf << " expected " << cells.size()
                  << " chart bars without error got " << host.reads.size() << " error="
                  << host.last_error() << '\n';
        return false;
    }
    // The first calculation already knows the day's size, including a
    // last bar made from just the 14:45 input.
    const bool counted = host.announced == static_cast<int>(cells.size());
    if (!counted)
        std::cerr << "FAIL " << hours << ' ' << tf << " expected " << cells.size()
                  << " bars, announced " << host.announced << '\n';
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const auto& read = host.reads[i];
        const auto [open, end] = cells[i];
        if (read.open != open || read.end != end || read.projected_end != end) {
            std::cerr << "FAIL " << hours << ' ' << tf << " expected chart " << open << '-' << end
                      << " got " << read.open << '-' << read.end << " projected end "
                      << read.projected_end << '\n';
            return false;
        }
        if (i && (host.reads[i - 1].next != open || read.previous != cells[i - 1].open)) {
            std::cerr << "FAIL " << hours << ' ' << tf << " expected adjacent opens "
                      << cells[i - 1].open << '/' << open << " got " << read.previous
                      << '/' << host.reads[i - 1].next << '\n';
            return false;
        }
    }
    return counted;
}

struct Hours {
    const char* text;
    Cell day, rest;
};

// A list that names a day with its usual opening and close changes no bar of it, neither
// asked for each minute nor from the cells kept for the minutes that follow.
bool usual_day(const Hours& hours, int width) {
    const auto tf = std::to_string(width);
    const auto frame = nc::parse_timeframe(tf);
    if (!frame) {
        std::cerr << "NOT COMPARED " << hours.text << ' ' << tf << " expected a timeframe got none\n";
        return false;
    }
    const SessionDates dates{{hours.day.open, hours.day.end}};
    internal::BarGrid kept;
    for (Time t = hours.day.open; t < hours.day.end; t += minute) {
        if (t >= hours.rest.open && t < hours.rest.end) continue;
        const Cell usual{session_intraday_bucket_open_ms(t, width * 60, "UTC", hours.text),
                         session_intraday_bucket_end_ms(t, width * 60, "UTC", hours.text)};
        const auto listed = dated_period(dates, t, *frame, "UTC", hours.text);
        if (!kept.holds(t)) dated_period(dates, dates.front(), t, *frame, "UTC", hours.text, &kept);
        const auto again = kept.holds(t) ? std::optional<SessionPeriod>(kept.at(t)) : listed;
        if (listed && listed->open == usual.open && listed->close == usual.end
            && again->open == usual.open && again->close == usual.end) continue;
        std::cerr << "FAIL " << hours.text << ' ' << tf << " at " << t << " expected " << usual.open
                  << '-' << usual.end << " got listed " << (listed ? listed->open : 0) << '-'
                  << (listed ? listed->close : 0) << " kept " << (again ? again->open : 0) << '-'
                  << (again ? again->close : 0) << '\n';
        return false;
    }
    return true;
}

// Nor does a text of its own for that day, the 6th of January 1970, that says what the usual one does.
bool same_text(const Hours& hours, int width) {
    const std::string text = hours.text, zone = "UTC", tf = std::to_string(width);
    SymInfo symbol;
    symbol.timezone = zone;
    symbol.session = text;
    symbol.session_corrections.emplace_back(19700106, text);
    const auto cell = [&](Time t) {
        return Cell{session_intraday_bucket_open_ms(t, width * 60, zone, text),
                    session_intraday_bucket_end_ms(t, width * 60, zone, text)};
    };
    const auto close = [&](Time t) { return pineforge::detail::symbol_session_time_close(t, tf, text, zone, tf); };
    for (Time t = hours.day.open; t < hours.day.end; t += minute) {
        if (t >= hours.rest.open && t < hours.rest.end) continue;
        const auto usual = cell(t);
        const auto usual_close = close(t);
        const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
        const auto own = cell(t);
        const auto own_close = close(t);
        if (own.open == usual.open && own.end == usual.end && (is_na(usual_close) || own_close == usual_close))
            continue;
        std::cerr << "FAIL own text " << text << ' ' << tf << " at " << t << " expected " << usual.open << '-'
                  << usual.end << " closing at " << usual_close << " got " << own.open << '-' << own.end
                  << " closing at " << own_close << '\n';
        return false;
    }
    return true;
}

// The morning alone: the day's last bar ends with its trading at 11:31.
bool half_day(int width, Cell last) {
    const auto frame = nc::parse_timeframe(std::to_string(width));
    const SessionDates dates{{stamp(930), stamp(1131)}};
    const auto listed = frame ? dated_period(dates, stamp(1115), *frame, "UTC", paused) : std::nullopt;
    if (listed && listed->open == last.open && listed->close == last.end) return true;
    std::cerr << "FAIL half day " << width << " expected " << last.open << '-' << last.end << " got "
              << (listed ? listed->open : 0) << '-' << (listed ? listed->close : 0) << '\n';
    return false;
}

struct Stream final : NativeStrategyHost {
    std::vector<Bar> confirmed;
    void on_native_bar(const Bar& bar, const NativeDecisionContext&) override {
        confirmed.push_back(bar);
    }
};

// `quiet` cells of this morning end before the first print.
bool live(int width, Cell crossing, Time prior, std::size_t quiet, bool by_trade) {
    const auto tf = std::to_string(width);
    const auto label = tf + (by_trade ? " trade" : " clock");
    auto spec = r4_test::spec("paused-session");
    spec.input_tf = spec.script_tf = tf;
    spec.session = paused;
    const Bar warmup{100, 100, 100, 100, 1, prior - day};
    Stream host;
    if (host.configure_native(spec).status != NativeSetupStatus::Applied
        || !host.stream_begin(&warmup, 1, tf, tf) || host.confirmed.size() != 1
        || !host.stream_push_tick({crossing.open, 1, 101, 1})
        || !host.stream_advance_time(stamp(1200))
        || !host.stream_push_tick({stamp(1300), 2, 102, 2})
        || !host.stream_advance_time(crossing.end - 1)) {
        std::cerr << "NOT COMPARED " << label << " expected warmup and two prints without error got "
                  << host.confirmed.size() << " bars error=" << host.last_error() << '\n';
        return false;
    }
    const auto before = host.confirmed.size();
    const bool delivered = by_trade ? host.stream_push_tick({crossing.end, 3, 103, 4})
                                    : host.stream_advance_time(crossing.end);
    if (!delivered || !host.stream_end(false)) {
        std::cerr << "NOT COMPARED " << label << " expected delivery at " << crossing.end
                  << " and stream end got " << host.last_error() << '\n';
        return false;
    }
    // Source: docs/pages/native-engine.md, "Batch OHLCV vs ticks vs quiet". expectation
    // corrected: 1 bar before and 2 at the end -> one more for each quiet cell,
    // because the clock makes the bars by default.
    if (before != 1 + quiet || host.confirmed.size() != 2 + quiet) {
        std::cerr << "FAIL " << label << " expected " << 1 + quiet << " bars before and "
                  << 2 + quiet << " at " << crossing.end
                  << " got " << before << '/' << host.confirmed.size() << '\n';
        return false;
    }
    const auto& bar = host.confirmed.back();
    if (bar.timestamp == crossing.open && bar.open == 101 && bar.close == 102 && bar.volume == 3)
        return true;
    std::cerr << "FAIL " << label << " expected " << crossing.open << " 101/102 volume 3 got "
              << bar.timestamp << ' ' << bar.open << '/' << bar.close << " volume " << bar.volume << '\n';
    return false;
}

struct Value {
    Bar bar{};
    Time end = 0;
};

struct Requests final : source::PineStrategyHost {
    struct Sites {
        Value fixed, selected;
    };
    struct Read {
        Time chart = 0;
        std::array<Sites, 2> modes;
    } current;
    std::vector<Read> reads;
    // Whether the bar that a request gave last counts as closed: fixed, then selected.
    std::array<std::array<bool, 2>, 2> closed{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, 2> cursors;
    std::string tf;

    explicit Requests(int width) : tf(std::to_string(width)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, tf, input_tf_, false, false);
        register_security_eval(1, tf, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        current.modes.at(id).fixed = {bar, time_close()};
        closed.at(id)[0] = complete;
    }
    void on_source_bar(const Bar& bar) override {
        const auto i = static_cast<std::uint64_t>(reads.size());
        for (bool ahead : {false, true}) {
            auto& cursor = cursors[ahead];
            if (!cursor) cursor.emplace(make_runtime_security_cursor(tf, ahead, false, false));
            cursor->feed({bar, i, i + 1}, [&](const Bar& value, bool complete) {
                source::PineRuntimeSecurityScope scope(*this, *cursor);
                current.modes[ahead].selected = {value, time_close()};
                closed[ahead][1] = complete;
            }, [] {});
        }
        current.chart = bar.timestamp;
        reads.push_back(current);
    }
};

bool request(int width, Cell crossing) {
    const auto bars = inputs(15, true);
    Requests host(width);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(paused);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    const auto label = "15->" + host.tf;
    if (!host.last_error().empty() || host.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << label << " expected " << bars.size()
                  << " chart reads without error got " << host.reads.size() << " error="
                  << host.last_error() << '\n';
        return false;
    }
    // The final price first appears on the first child with lookahead,
    // otherwise on the last child. The preceding chart bars cannot see it.
    const Time last = crossing.end - 15 * minute;
    const auto final = std::find_if(bars.begin(), bars.end(), [last](const Bar& bar) {
        return bar.timestamp == last;
    });
    if (final == bars.end()) {
        std::cerr << "NOT COMPARED " << label << " expected child at " << last << " got none\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& read = host.reads[i];
        if (read.chart != bars[i].timestamp) {
            std::cerr << "NOT COMPARED " << label << " expected chart " << bars[i].timestamp
                      << " got " << read.chart << '\n';
            return false;
        }
        if (read.chart > last) continue;
        for (bool ahead : {false, true}) {
            const Time first = ahead ? crossing.open : last;
            const auto& sites = read.modes[ahead];
            for (const auto* value : {&sites.fixed, &sites.selected}) {
                const auto& bar = value->bar;
                const bool visible = bar.timestamp == crossing.open;
                if (read.chart < first && !visible && bar.close != final->close) continue;
                if (read.chart >= first && visible && value->end == crossing.end
                    && bar.volume == width / 15 && bar.close == final->close) continue;
                std::cerr << "FAIL " << label << (ahead ? " on" : " off")
                          << (value == &sites.fixed ? " fixed" : " runtime")
                          << " at " << read.chart << " expected " << crossing.open << '-' << crossing.end
                          << " first at " << first << " children " << width / 15
                          << " close " << final->close << " got "
                          << bar.timestamp << '-' << value->end << " children " << bar.volume
                          << " close " << bar.close << '\n';
                ok = false;
            }
        }
    }
    return ok;
}

// With lookahead the run's last requested bar is known whole from its first chart bar on.
// It counts as closed there: the chart's last bar, 14:45 to 15:01, ends with it.
bool last_request(int width, const Cells& cells, bool listed) {
    const auto label = "last 15->" + std::to_string(width) + (listed ? " listed" : "");
    const auto bars = inputs(15, true);
    Requests host(width);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(paused);
    if (listed && !host.set_symbol_calendar({{stamp(930), stamp(1501)}})) {
        std::cerr << "NOT COMPARED " << label << " expected one listed day got none\n";
        return false;
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty() || host.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << label << " expected " << bars.size()
                  << " chart reads without error got " << host.reads.size() << " error="
                  << host.last_error() << '\n';
        return false;
    }
    const auto& ahead = host.reads.back().modes[1];
    const Time open = cells.back().open;
    if (ahead.fixed.bar.timestamp == open && ahead.selected.bar.timestamp == open
        && host.closed[1][0] && host.closed[1][1]) return true;
    std::cerr << "FAIL " << label << " expected " << open << " closed 1/1 got "
              << ahead.fixed.bar.timestamp << '/' << ahead.selected.bar.timestamp << " closed "
              << host.closed[1][0] << '/' << host.closed[1][1] << '\n';
    return false;
}

bool across_break(int width, const Cells& cells, std::size_t index) {
    const auto crossing = cells[index];
    bool ok = request(width, crossing);
    ok &= chart(paused, width, cells);
    for (bool trade : {false, true}) ok &= live(width, crossing, cells.back().open, index, trade);
    return ok;
}

struct CloseReader final : source::PineStrategyHost {
    struct Read { Cell own, containing, delivered; };
    std::vector<Read> reads;
    Cell latest{};
    const std::string tf;

    explicit CloseReader(int width) : tf(std::to_string(width)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(paused);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, tf, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) latest = {bar.timestamp, time_close()};
    }
    void on_source_bar(const Bar& bar) override {
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        reads.push_back({{bar.timestamp, time_close()},
                         {pine_time(bar.timestamp, tf, "", "", script_tf_, tz, hours),
                          pine_time_close(bar.timestamp, tf, "", "", script_tf_, tz, hours)},
                         latest});
    }
};

// Each column names a bar in the day's timetable above, counting from one.
// Zero means no value yet; -1 means the previous day's last bar.
struct CloseRow {
    Cell own;
    std::array<int, 6> containing, delivered;  // 45, 60, 90, 120, 180, 240 minutes
};

bool request_closes(int chart_width, const std::vector<CloseRow>& first,
                    const std::vector<CloseRow>& full) {
    const std::array<int, 6> widths{45, 60, 90, 120, 180, 240};
    const std::array<Cells, 6> periods{width45, controls(60, true), width90,
                                       controls(120, true), width180, width240};
    // Begin partway through the first morning. The finer input starts at
    // 11:00, so neither the 45 nor the 90 ending at 11:00 has a row yet.
    std::vector<Bar> chart, fine;
    std::vector<CloseRow> rows;
    // Use three consecutive weekdays, the 16th through the 18th, in UTC.
    const Time start = nc::native_civil_days(2024, 10, 16) * day - stamp(0);
    for (int d = 0; d < 3; ++d) {
        const Time shift = start + d * day;
        for (const auto& row : d == 0 ? first : full) {
            rows.push_back(row);
            chart.push_back({1, 1, 1, 1, 1, row.own.open + shift});
        }
        for (auto bar : inputs(15, true)) {
            if (d == 0 && bar.timestamp < stamp(1100)) continue;
            bar.timestamp += shift;
            fine.push_back(bar);
        }
    }
    bool ok = true;
    const auto chart_tf = std::to_string(chart_width);
    for (std::size_t k = 0; k < widths.size(); ++k) {
        // Use whole chart bars when they tile a request. Otherwise a
        // request can finish inside a chart bar and needs finer inputs.
        const bool whole = widths[k] % chart_width == 0;
        const auto& bars = whole ? chart : fine;
        CloseReader host(widths[k]);
        host.run(bars.data(), static_cast<int>(bars.size()), whole ? chart_tf : "15", chart_tf);
        const auto label = chart_tf + "->" + host.tf;
        if (host.last_run_status() || !host.last_error().empty() || host.reads.size() != rows.size()) {
            std::cerr << "NOT COMPARED " << label << " expected " << rows.size()
                      << " reads, status 0 and no error, got " << host.reads.size() << ", "
                      << host.last_run_status() << ", " << host.last_error() << '\n';
            return false;
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& got = host.reads[i];
            const auto& row = rows[i];
            if (got.own.open != chart[i].timestamp) {
                std::cerr << "NOT COMPARED " << label << " row " << i << " expected chart open "
                          << chart[i].timestamp << ", got " << got.own.open << '\n';
                return false;
            }
            const Time shift = chart[i].timestamp - row.own.open;
            const auto period = [&](int n) -> Cell {
                if (!n) return {};
                const auto& cell = n < 0 ? periods[k].back() : periods[k].at(n - 1);
                const Time offset = n < 0 ? shift - day : shift;
                return {cell.open + offset, cell.end + offset};
            };
            const auto compare = [&](const char* name, Cell value, Cell expected) {
                if (value.open == expected.open && value.end == expected.end) return;
                std::cerr << "FAIL " << label << " row " << i << ' ' << name << " expected "
                          << expected.open << '-' << expected.end << ", got "
                          << value.open << '-' << value.end << '\n';
                ok = false;
            };
            compare("chart", got.own, {chart[i].timestamp, row.own.end + shift});
            compare("containing", got.containing, period(row.containing[k]));
            compare("delivered", got.delivered, period(row.delivered[k]));
        }
    }
    return ok;
}

}  // namespace

int main() {
    bool ok = grid(paused, 45, width45);
    ok &= grid(paused, 90, width90);
    ok &= grid(paused, 180, width180);
    ok &= grid(paused, 240, width240);
    for (int width : {15, 60, 120}) ok &= chart(paused, width, controls(width, true));
    ok &= chart(paused, 240, width240);
    for (const auto& hours : {Hours{paused, {stamp(930), stamp(1501)}, {stamp(1131), stamp(1300)}},
                              Hours{restart, {stamp(930), stamp(1501)}, {stamp(1131), stamp(1300)}},
                              Hours{continuous, {stamp(930), stamp(1501)}, {}},
                              Hours{counted, {stamp(900), stamp(1531)}, {stamp(1137), stamp(1230)}}}) {
        for (int width : {1, 5, 15, 30, 45, 60, 75, 90, 120, 180, 240})
            ok &= usual_day(hours, width) && same_text(hours, width);
    }
    ok &= half_day(15, {stamp(1115), stamp(1131)});
    ok &= half_day(45, {stamp(1100), stamp(1131)});
    for (bool listed : {false, true}) {
        ok &= last_request(120, controls(120, true), listed);
        ok &= last_request(240, width240, listed);
    }
    ok &= last_request(90, width90, true);
    for (int width : {5, 15, 30, 60, 120}) ok &= grid(paused, width, controls(width, true));
    for (int width : {5, 15, 30, 45, 60, 75, 90, 180}) {
        ok &= grid(restart, width, controls(width, true));
        ok &= grid(continuous, width, controls(width, false));
    }
    ok &= across_break(45, width45, 2);
    ok &= across_break(75, width75, 1);
    ok &= across_break(90, width90, 1);
    ok &= across_break(180, width180, 0);
    // The first day starts on the second chart bar. Repeat the full day
    // twice so that a carried value must belong to the right date.
    const CloseRow last{{stamp(1400), stamp(1501)}, {5, 4, 3, 2, 2, 1}, {6, 4, 3, 2, 2, 1}};
    ok &= request_closes(90,
        {{width90[1], {3, 2, 2, 1, 1, 1}, {4, 3, 2, 1, 1, 0}}, last},
        {{width90[0], {1, 1, 1, 1, 1, 1}, {2, 1, 1, -1, -1, -1}},
         {width90[1], {3, 2, 2, 1, 1, 1}, {4, 3, 2, 1, 1, -1}}, last});
    const auto hours = controls(60, true);
    ok &= request_closes(60,
        {{hours[1], {2, 2, 1, 1, 1, 1}, {0, 2, 0, 1, 0, 0}},
         {hours[2], {3, 3, 2, 2, 1, 1}, {4, 3, 2, 1, 1, 0}}, last},
        {{hours[0], {1, 1, 1, 1, 1, 1}, {1, 1, -1, -1, -1, -1}},
         {hours[1], {2, 2, 1, 1, 1, 1}, {2, 2, 1, 1, -1, -1}},
         {hours[2], {3, 3, 2, 2, 1, 1}, {4, 3, 2, 1, 1, -1}}, last});
    return ok ? 0 : 1;
}
