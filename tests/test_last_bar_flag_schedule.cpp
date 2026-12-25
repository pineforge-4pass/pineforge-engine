#include "../src/native_execution_consumer.hpp"
#include "../src/source/order_link_run.hpp"

#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    // How many days the daily limits have begun so far.
    static std::int64_t limits_days(const OrderLink& link) { return link.run_->risk.state().day.value_or(0); }
};
}  // namespace pineforge::source

// Which bar is the first of its session and which is the last: one row for each
// kind of bar, with the source of its value. The chart answers, and a request of
// another symbol over the same bars and lists. The chart learns from its next bar
// where a day ends that no list names. A request doesn't: recorded on TradingView, a
// requested bar that was the only one of its day and ended ahead of the hours isn't
// the last one. A live run answers while the bar forms and at its end. A day of the
// daily limits begins with the first bar of the run and with each first bar of the
// chart, and with no other one. The hours, dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day = 1440 * minute;

// January 2030: the 1st is a Tuesday, the 5th a Saturday. Clock times past 24:00
// belong to the next date: 2545 is 01:45.
constexpr Stamp at(int date, int clock) {
    return 1'893'456'000'000 + (date - 1) * day + (clock / 100 * 60 + clock % 100) * minute;
}

// Recorded on TradingView; stated in our pages and headers, or following from
// the rule there; or only what release 1.16.0 gave.
enum Source { Recorded, Rule, Release };
enum Side { Both, Chart, Request };
// All bars at once, also with the final one still forming. Or the first piece at
// once and the others live, bar by bar or trade by trade.
enum Run { Batch, Forming, Live, Trades };

const char* name_of(Source source) {
    return source == Recorded ? "recorded" : source == Rule ? "by the rule" : "as in 1.16.0";
}

const char* name_of(Run run) {
    return run == Batch ? "batch" : run == Forming ? "final bar forming" : run == Live ? "live" : "live by trades";
}

// Bars from the opening of the first to the opening of the last. In a list: a
// trading day from its opening to its close.
struct Piece {
    int date, from, to;
};

struct Lists {
    const char* name = "no list";
    std::vector<std::pair<int, const char*>> hours;  // of single dates
    std::vector<int> holidays;
    std::vector<Piece> calendar;
    std::vector<Piece> daily;  // the bars of a daily feed
};

// The four digits are session.isfirstbar, session.islastbar and the same two
// with _regular: 0101 is a last bar.
struct Want {
    int date, clock;
    const char* flags;
    Side side = Both;
};

struct Row {
    const char* name;
    Source source;
    std::vector<const char*> hours;
    std::vector<Lists> lists;  // one run with each of them, or one without a list
    std::vector<Piece> bars;
    std::vector<Want> want;
    std::vector<Run> runs = {Batch};
    std::vector<const char*> kinds = {""};  // what the host calls the session, or nothing
    const char* timeframe = "15";
    // Where the requested symbol differs from the chart's.
    const Lists* requested_lists = nullptr;
    const char* requested_kind = nullptr;
    const char* zone = "UTC";  // of the hours; the pieces are in UTC
    // Of early and late trading, if the host names them. Of an extended chart it names 0400-2000, unless the row has
    // others or says `untold`.
    const char* extended_hours = "";
    const char* regular_hours = "";  // beside hours that hold the whole day
};
constexpr const char* untold = "untold";

class Reader final : public source::PineStrategyHost {
public:
    struct Look {
        Stamp open;
        std::string flags;
        std::int64_t limits_days = 0;
    };
    // The calculations that read the chart's flags: all, none, all but the first
    // of each bar, or those of every third bar.
    enum Reads { Every, None, Later, Third };
    std::vector<Look> chart, request;
    std::string asks;  // the timeframe to request of symbol B
    bool asks_itself = false;  // requests the chart's own symbol and timeframe
    bool every_trade = false;
    Reads reads = Every;
    Stamp reads_from = 0;  // the first chart bar whose flags the script reads
    int worked_out = 0;    // chart bars whose flags were worked out, read or not
    std::vector<Stamp> buys;  // the bars at whose close it buys, to sell after the fill

    std::string flags() const {
        std::string digits;
        for (const bool flag : {bool(session_isfirstbar_), bool(session_islastbar_),
                                bool(session_isfirstbar_regular_), bool(session_islastbar_regular_)})
            digits += flag ? '1' : '0';
        return digits;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!asks.empty()) register_security_eval(0, "B", asks, input_tf_, false, false, false);
        if (asks_itself) register_security_eval(0, input_tf_, input_tf_, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { request.push_back({bar.timestamp, flags()}); }
    void on_source_bar(const Bar& bar) override {
        calculation_ = bar.timestamp == open_ ? calculation_ + 1 : 1;
        open_ = bar.timestamp;
        const bool read = reads == Every || (reads == Later && calculation_ > 1)
            || (reads == Third && pine_bar_index() % 3 == 0);
        if (read && open_ >= reads_from)
            chart.push_back({open_, flags(), source::OrderLinkTest::limits_days(link_)});
        worked_out += !chart_flags_.unread;
        if (live_position_size() > 0) strategy_close("A");
        else if (std::find(buys.begin(), buys.end(), open_) != buys.end()) strategy_entry("A", true);
    }
    Stamp open_ = 0;
    int calculation_ = 0;  // of this bar, counted from 1
};
}  // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const auto* reader = dynamic_cast<Reader*>(static_cast<pineforge::BacktestEngine*>(handle));
        const std::string every = reader && reader->every_trade ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every +
            ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

namespace {
// Hands the lists to the chart or to symbol B.
bool give(Reader& host, bool requested, const Lists& lists) {
    bool ok = true;
    for (const auto& [date, hours] : lists.hours) {
        const int listed = 20300100 + date;
        ok &= requested ? host.set_symbol_facts("B", "session_corrections", std::to_string(listed) + '=' + hours)
                        : host.add_session_correction(listed, hours);
    }
    for (const int date : lists.holidays) {
        const int listed = 20300100 + date;
        ok &= requested ? host.set_symbol_facts("B", "session_holidays", std::to_string(listed))
                        : host.add_session_holiday(listed);
    }
    std::vector<std::pair<Stamp, Stamp>> days;
    std::string rows;
    for (const auto& listed : lists.calendar) {
        days.emplace_back(at(listed.date, listed.from), at(listed.date, listed.to));
        rows += (rows.empty() ? "" : "\n") + std::to_string(days.back().first) + ','
            + std::to_string(days.back().second);
    }
    if (!days.empty())
        ok &= requested ? host.set_symbol_facts("B", "session_calendar", rows) : host.set_symbol_calendar(days);
    std::vector<Bar> daily;
    std::vector<Stamp> closes;
    for (const auto& listed : lists.daily) {
        daily.push_back({100, 100, 100, 100, 1, at(listed.date, listed.from)});
        closes.push_back(at(listed.date, listed.to));
    }
    const int count = static_cast<int>(daily.size());
    if (count) ok &= requested ? host.set_symbol_feed("B", "D", daily.data(), closes.data(), count)
                               : host.set_native_security_feed("D", daily.data(), count);
    return ok;
}

// The first `known` bars at once and the others live, up to `end`.
bool stream(Reader& host, const std::vector<Bar>& bars, std::size_t known, const std::string& tf, Stamp end) {
    bool ok = known < bars.size() && host.stream_begin(bars.data(), static_cast<int>(known), tf, tf);
    if (!host.every_trade) {
        for (auto i = known; ok && i < bars.size(); ++i) ok = host.stream_push_bar(bars[i]);
        return ok && host.stream_end(false);
    }
    // Two trades for each bar. The marker after a trade asks for a calculation
    // there, and one before the first trade announces the markers.
    std::uint64_t sequence = 0;
    ok = ok && host.stream_push_calculation(bars[known].close, bars[known].timestamp);
    for (auto i = known; ok && i < bars.size(); ++i) {
        for (const Stamp time : {bars[i].timestamp + 1000, bars[i].timestamp + 2000}) {
            ok = ok && host.stream_push_tick({time, ++sequence, bars[i].close, 1})
                && host.stream_push_calculation(bars[i].close, time);
        }
    }
    return ok && host.stream_advance_time(end) && host.stream_end(false);
}

bool play(const Row& row, const char* hours, const Lists& lists, const char* kind, Run run) {
    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << ' ' << row.name << " [" << hours << "; " << (*kind ? kind : "no kind told") << "; "
                         << lists.name << "; " << name_of(run) << "]: ";
    };
    // Flat bars of volume 1. The price counts them.
    const std::string tf = row.timeframe;
    const Stamp step = tf == "D" ? day : std::stoi(tf) * minute;
    std::vector<Bar> bars;
    std::vector<Stamp> ends;
    std::size_t known = 0;
    for (const auto& piece : row.bars) {
        for (Stamp open = at(piece.date, piece.from); open <= at(piece.date, piece.to); open += step) {
            const double price = 100 + static_cast<double>(bars.size());
            if (!ends.empty()) ends.back() = std::min(ends.back(), open);
            bars.push_back({price, price, price, price, 1, open});
            ends.push_back(open + step);
        }
        if (!known) known = bars.size();
    }

    Reader host;
    host.every_trade = run == Trades;
    host.set_syminfo_timezone(row.zone);
    host.set_syminfo_session(hours);
    const int count = static_cast<int>(bars.size());
    bool ok = !bars.empty() && (!*kind || host.set_syminfo_string("session_kind", kind)) && give(host, false, lists);
    const auto whole_day = [&](const std::string& its_kind) -> std::string {
        const std::string named = row.extended_hours;
        return named == untold ? "" : named.empty() && its_kind == "extended" ? "0400-2000" : named;
    };
    const auto told = whole_day(kind);
    if (!told.empty()) ok = ok && host.set_syminfo_string("extended_hours", told.c_str());
    if (*row.regular_hours) ok = ok && host.set_syminfo_string("regular_hours", row.regular_hours);
    // A live run takes no bars of another symbol.
    const bool asks = run == Batch && std::any_of(row.want.begin(), row.want.end(),
        [](const Want& want) { return want.side != Chart; });
    if (ok && asks) {
        host.asks = tf;
        const char* const its_kind = row.requested_kind ? row.requested_kind : kind;
        const auto its_hours = whole_day(its_kind);
        ok = host.set_symbol_facts("B", "timezone", row.zone)
            && host.set_symbol_facts("B", "session", hours)
            && (!*its_kind || host.set_symbol_facts("B", "session_kind", its_kind))
            && (its_hours.empty() || host.set_symbol_facts("B", "extended_hours", its_hours))
            && give(host, true, row.requested_lists ? *row.requested_lists : lists)
            && host.set_symbol_feed("B", tf, bars.data(), ends.data(), count);
    }
    if (ok && (run == Live || run == Trades)) {
        ok = stream(host, bars, known, tf, ends.back());
    } else if (ok && (run != Forming || host.set_realtime_tail(true, count + 1))) {
        host.run(bars.data(), count, tf, tf);
        ok = host.last_run_status() == 0;
    }
    if (!ok || !host.last_error().empty()) {
        say("NOT COMPARED") << "expected a run over " << count << " bars without an error, got "
                            << (ok ? "" : "a refusal, ") << '\'' << host.last_error() << "'\n";
        return false;
    }

    std::size_t compared = 0;
    const auto compare = [&](const char* who, Side side, const std::vector<Reader::Look>& looks) {
        for (const auto& want : row.want) {
            if (want.side != Both && want.side != side) continue;
            // A bar that forms is read at its two trades and at its end.
            const std::size_t least = run == Trades ? 3 : 1;
            std::size_t seen = 0;
            ++compared;
            for (const auto& look : looks) {
                if (look.open != at(want.date, want.clock)) continue;
                ++seen;
                if (look.flags == want.flags) continue;
                say("FAIL") << who << " at " << want.date << " January, " << want.clock << ": expected "
                            << want.flags << ' ' << name_of(row.source) << ", got " << look.flags << '\n';
                ok = false;
            }
            if (seen >= least) continue;
            say("NOT COMPARED") << who << " at " << want.date << " January, " << want.clock << ": expected "
                                << least << " or more readings of this bar, got " << seen << '\n';
            ok = false;
        }
    };
    compare("chart", Chart, host.chart);
    if (asks) compare("request", Request, host.request);
    // The first bar of the run begins a day of the limits in any case.
    Reader::Look before{};
    for (const auto& look : host.chart) {
        const auto begun = look.limits_days - before.limits_days;
        const int first = look.open != before.open && (!before.open || look.flags.front() == '1');
        before = look;
        if (begun == first) continue;
        const auto minutes = (look.open - at(1, 0)) / minute;
        say("FAIL") << "the daily limits at " << minutes / 1440 + 1 << " January, "
                    << minutes / 60 % 24 * 100 + minutes % 60 << ": expected " << first
                    << " new day as session.isfirstbar says, got " << begun << '\n';
        ok = false;
    }
    if (!compared) {
        say("NOT COMPARED") << "expected a bar to compare, got none\n";
        return false;
    }
    return ok;
}

bool check_all(std::initializer_list<Row> rows) {
    bool ok = true;
    for (const auto& row : rows) {
        const auto lists = row.lists.empty() ? std::vector<Lists>(1) : row.lists;
        for (const char* hours : row.hours)
            for (const auto& listed : lists)
                for (const char* kind : row.kinds)
                    for (const Run run : row.runs) ok &= play(row, hours, listed, kind, run);
    }
    return ok;
}

const std::vector<const char*> one{"0800-1200"};
// U and S both go on with the session after a break. The recordings have U.
const std::vector<const char*> joined{"0800-0900U1000-1200", "0800-0900S1000-1200"};
const std::vector<const char*> comma{"0800-0900,1000-1200"};

// The kind of the chart: nobody told it, or the host named it.
const std::vector<const char*> plain{""};
const std::vector<const char*> named{"extended"};
const std::vector<const char*> either{"", "extended"};

const Lists none{};
// Lists that say nothing about the days of a row.
const Lists other_hours{"hours of the 10th", {{10, "0800-1000"}}, {}, {}, {}};
const Lists other_holiday{"a holiday on the 10th", {}, {10}, {}, {}};
const Lists other_calendar{"a calendar of the 10th", {}, {}, {{10, 800, 1200}}, {}};
const std::vector<Lists> another{other_hours, other_holiday, other_calendar};
const std::vector<Lists> none_or_another{none, other_hours, other_holiday, other_calendar};
// Lists that end the 2nd at 10:00.
const Lists short_hours{"hours of the 2nd", {{2, "0800-1000"}}, {}, {}, {}};
const Lists short_calendar{"a calendar with a short 2nd", {}, {}, {{2, 800, 1000}, {3, 800, 1200}}, {}};
const std::vector<Lists> short_day{short_hours, short_calendar};

const std::vector<Run> every_run{Batch, Forming, Live, Trades};
const std::vector<Run> bar_runs{Batch, Forming, Live};

// Hours from 08:00 to 12:00. 11:45 + 0:15 = 12:00 is their end,
// 09:45 + 0:15 = 10:00 lies inside them.
bool one_window() {
    const std::vector<Piece> full{{1, 800, 1145}, {2, 800, 1145}, {3, 800, 1145}};
    const std::vector<Piece> short_2nd{{2, 800, 945}, {3, 800, 1145}};
    return check_all({
        {"the first bar of a day", Recorded, one, {}, full, {{3, 800, "1010"}}},
        {"the first bar of a day that opens late", Recorded, one, {},
         {{1, 800, 1145}, {2, 830, 1145}}, {{2, 830, "1010"}}, {Batch, Trades}},
        {"the bars beside a gap", Recorded, one, {},
         {{2, 800, 930}, {2, 1015, 1145}, {3, 800, 1145}}, {{2, 930, "0000"}, {2, 1015, "0000"}}},
        {"the last bar of a day", Recorded, one, {}, full, {{2, 1145, "0101"}}},
        {"the final bar, at the end of the hours", Recorded, one, {},
         {{1, 800, 1145}, {2, 800, 1145}}, {{2, 1145, "0101"}}, every_run},
        {"the final bar, inside the hours", Rule, one, {},
         {{1, 800, 1145}, {2, 800, 945}}, {{2, 945, "0000"}}, every_run},
        // 19:00 + 0:15 = 19:15, and this night ends at 16:00 of the next date.
        {"the final bar, inside a night", Recorded, {"1700-1600"}, {},
         {{1, 1700, 3945}, {2, 1700, 1900}}, {{2, 1900, "0000"}}},
        // Expectation corrected for the request, here and in the rows below that name it: 0101 -> 0000, because a
        // requested day ends on schedule (docs/pages/live-surface.md). 09:45 + 0:15 = 10:00 isn't the end.
        {"an early end", Recorded, one, {}, short_2nd, {{2, 945, "0101", Chart}, {2, 945, "0000", Request}}},
        {"an early end, listed", Recorded, one, short_day, short_2nd, {{2, 945, "0101"}}},
        // 09:30 + 0:15 = 09:45, a bar short of the listed end.
        {"the bar before a missing last one, listed", Recorded, one, short_day,
         {{2, 800, 930}, {3, 800, 1145}}, {{2, 930, "0000"}}},
        {"an early end that the list does not name", Rule, one, another, short_2nd, {{2, 945, "0000"}}},
        // 11:00 + 1:00 = 12:00, cut at 11:30.
        {"a last bar that the close cuts", Recorded, {"0800-1130"}, {},
         {{2, 800, 1100}, {3, 800, 1100}}, {{2, 1100, "0101"}}, {Batch}, plain, "60"},
        // Expectation corrected for the request: 1111 -> 1010, for the same reason. This is the recorded one.
        {"the only bar of a day", Rule, one, {},
         {{1, 800, 1145}, {2, 800, 800}, {3, 800, 1145}}, {{2, 800, "1111", Chart}, {2, 800, "1010", Request}}},
        // Hours that name no days hold for a Saturday with bars as well.
        {"a Saturday", Rule, one, {none, other_hours, other_holiday, other_calendar},
         {{4, 800, 1145}, {5, 800, 1145}, {7, 800, 1145}}, {{5, 800, "1010"}, {5, 1145, "0101"}}},
        {"a Saturday that ends early", Rule, one, {},
         {{4, 800, 1145}, {5, 800, 945}, {7, 800, 1145}}, {{5, 945, "0101", Chart}, {5, 945, "0000", Request}}},
        {"a Saturday that ends early, not in the list", Rule, one, another,
         {{4, 800, 1145}, {5, 800, 945}, {7, 800, 1145}}, {{5, 945, "0101", Chart}, {5, 945, "0000", Request}}},
        {"the bar before a missing last one, a Saturday in the calendar", Rule, one,
         {{"a calendar with a short 5th", {}, {}, {{4, 800, 1200}, {5, 800, 1000}, {7, 800, 1200}}, {}}},
         {{4, 800, 1145}, {5, 800, 930}, {7, 800, 1145}}, {{5, 930, "0000"}}},
        {"the first bar of the run, inside a day", Release, one, {},
         {{2, 900, 1145}, {3, 800, 1145}}, {{2, 900, "1010"}}},
    });
}

// A share in New York. In winter its hours are 14:30 to 21:00 UTC, its early and late trading runs from 09:00 to 01:00.
const std::vector<const char*> share_hours{"0930-1600"};
constexpr const char* new_york = "America/New_York";

// The same hours with early bars from 04:00 on and late ones up to 20:00.
// 11:45 + 0:15 = 12:00 ends the regular day, 19:45 + 0:15 = 20:00 the whole one.
// A chart whose host names no kind learns it from its first early or late bar where the host has named the hours of
// such trading, if one date in twenty of its file has such bars. A request does not look at other days, so there the
// host has to name the kind.
bool early_and_late_bars() {
    const std::vector<Piece> full{{2, 400, 1945}, {3, 400, 1945}};
    // The same bars, but a live run gets the late ones of the 2nd with its feed. With late bars in its history none
    // begins where nobody told when such trading ends (docs/pages/live-surface.md).
    const std::vector<Piece> late_with_the_feed{{2, 400, 1145}, {2, 1200, 1945}, {3, 400, 1945}};
    const std::vector<Piece> ends_at_18{{2, 400, 1745}, {3, 400, 1745}};
    // One early bar on the 2nd, one late bar at the close of the 3rd, and only
    // regular bars on the other days.
    const std::vector<Piece> thin{{1, 800, 1145}, {2, 700, 700}, {2, 800, 1145}, {3, 800, 1200},
                                  {4, 800, 1145}, {7, 800, 1145}};
    const std::vector<Run> batch_and_live{Batch, Live};
    const std::vector<Lists> with_a_short_2nd{none, other_hours, other_holiday, other_calendar, short_hours,
                                              short_calendar};
    return check_all({
        {"the first early bar", Recorded, one, {}, full, {{3, 400, "1000"}}},
        {"early and late bars inside the day", Recorded, one, {}, full, {{2, 745, "0000"}, {2, 1200, "0000"}}},
        {"the first regular bar after early ones", Recorded, one, {}, full, {{3, 800, "0010"}}},
        {"the same with a break in the hours", Rule, joined, {},
         {{2, 400, 845}, {2, 1000, 1945}, {3, 400, 845}}, {{3, 800, "0010"}}},
        {"the first regular bar without early ones", Rule, one, {},
         {{2, 400, 1945}, {3, 800, 1945}}, {{3, 800, "1010"}}, {Batch}, either},
        {"the last regular bar before a late one", Recorded, one, {}, full, {{2, 1145, "0001"}}, {Batch}, either},
        {"the same before the first late bar of the chart", Recorded, one, none_or_another,
         {{2, 800, 1145}, {2, 1300, 1300}, {3, 800, 1145}}, {{2, 1145, "0001"}}, {Batch}, either},
        {"the last late bar", Recorded, one, {}, full, {{2, 1945, "0100"}}, {Batch}, either},
        {"the last late bar as the final one", Recorded, one, {}, full, {{3, 1945, "0100", Chart}}, bar_runs, named},
        {"the same where nobody told the hours", Recorded, one, {}, full, {{3, 1945, "0100", Chart}}},
        // Expectation corrected: 0100 -> 0000, because nobody told that such trading ends at 20:00, and as long as bars
        // come in none is known behind this one (docs/pages/live-surface.md).
        {"the same while bars still come in", Rule, one, {}, late_with_the_feed, {{3, 1945, "0000", Chart}},
         {Forming, Live}},
        // No bar reaches 20:00 on these days, so none ends the whole day.
        {"days without a bar at 19:45", Recorded, one, none_or_another, thin,
         {{2, 1145, "0001"}, {3, 1145, "0001"}, {3, 1200, "0000"}, {4, 1145, "0001"}}, batch_and_live, named},
        {"the same of a share in New York, learned from the bars", Recorded, share_hours, none_or_another,
         {{1, 1430, 2045}, {2, 1330, 1330}, {2, 1430, 2045}, {3, 1430, 2100}, {4, 1430, 2045}, {7, 1430, 2045}},
         {{2, 2045, "0001", Chart}, {3, 2045, "0001", Chart}, {3, 2100, "0000", Chart}, {4, 2045, "0001", Chart}},
         batch_and_live, plain, "15", nullptr, nullptr, new_york, "0400-2000"},
        {"a day before the first early or late bar", Rule, one, none_or_another, thin,
         {{1, 1145, "0101"}}, batch_and_live},
        {"the last regular bar as the final one", Rule, one, {},
         {{2, 400, 1945}, {3, 400, 1145}}, {{3, 1145, "0001", Chart}}, bar_runs, named},
        {"the same of a share in New York", Rule, share_hours, {}, {{2, 900, 2445}, {3, 900, 2045}},
         {{3, 2045, "0001", Chart}}, bar_runs, plain, "15", nullptr, nullptr, new_york, "0400-2000"},
        // Where nobody told the hours of such trading each date ends with its last bar, as on release 1.16.0.
        {"the same where nobody told the hours", Release, one, {},
         {{2, 400, 1145}, {2, 1200, 1945}, {3, 400, 1145}}, {{3, 1145, "0101", Chart}}, bar_runs},
        // 17:45 + 0:15 = 18:00 lies inside the late trading.
        {"late trading that ends early", Recorded, one, none_or_another, ends_at_18,
         {{2, 1745, "0000"}, {3, 1745, "0000", Chart}}, bar_runs, named},
        {"the same of a share in New York", Recorded, share_hours, none_or_another, {{2, 900, 2245}, {3, 900, 2245}},
         {{2, 2245, "0000"}, {3, 2245, "0000", Chart}}, bar_runs, plain, "15", nullptr, nullptr, new_york, "0400-2000"},
        // New York is no exception: there, too, the run knows these hours only if the host names them.
        {"the same share, its hours untold", Rule, share_hours, none_or_another, {{2, 900, 2245}, {3, 900, 2245}},
         {{2, 2245, "0100", Chart}}, {Batch}, plain, "15", nullptr, nullptr, new_york},
        {"the same where nobody told the hours", Release, one, none_or_another, ends_at_18,
         {{2, 1745, "0100", Chart}}},
        // Expectation corrected for the request, here and in the rows below: 0000 -> 0100, because nobody told where
        // its late trading ends either. So its bars tell it, as those of the chart do (docs/pages/live-surface.md).
        {"a request of the same", Rule, one, none_or_another, ends_at_18, {{2, 1745, "0100", Request}}},
        // Nothing says that the day is short: 09:45 is the last bar before 12:00. Expectation corrected for the
        // request: 0001 -> 0000, because its day ends on schedule.
        {"a gap up to the late trading", Rule, one, {}, {{2, 800, 945}, {2, 1200, 1745}, {3, 800, 1145}},
         {{2, 945, "0001", Chart}, {2, 945, "0000", Request}}, {Batch}, either},
        // Expectation corrected at 06:45 where nobody told the hours: 0000 -> 0100 for the chart, because bars that are
        // alone on their date are a session of their own, as the late ones below. So it was on release 1.16.0.
        {"a day of early bars", Release, one, with_a_short_2nd, {{1, 800, 1145}, {2, 400, 645}, {3, 800, 1145}},
         {{2, 400, "1000"}, {2, 645, "0100", Chart}}},
        {"a day of early bars in a request", Rule, one, with_a_short_2nd,
         {{1, 800, 1145}, {2, 400, 645}, {3, 800, 1145}}, {{2, 645, "0100", Request}}},
        {"the same on a chart with early trading", Rule, one, with_a_short_2nd,
         {{1, 800, 1145}, {2, 400, 645}, {3, 800, 1145}}, {{2, 400, "1000"}, {2, 645, "0000"}}, {Batch}, named},
        // Expectation corrected at 15:00 where nobody calls the chart an extended one: 0000 -> 0100, because bars that
        // are alone on their date are a session of their own and no late trading. So it was on release 1.16.0.
        {"a day of late bars", Rule, one, {}, {{1, 800, 1145}, {2, 1300, 1500}, {3, 800, 1145}},
         {{2, 1300, "1000"}, {2, 1500, "0100"}, {3, 1145, "0101"}}},
        {"the same on a chart with late trading", Rule, one, {}, {{1, 800, 1145}, {2, 1300, 1500}, {3, 800, 1145}},
         {{2, 1300, "1000"}, {2, 1500, "0000"}, {3, 1145, "0001"}}, {Batch}, named},
        // Nobody says here where the regular hours end. On the 3rd the data stop at
        // 12:00: the plain flag waits for 20:00, the regular one learns from the data.
        // Expectation corrected for the request: 0001 -> 0000, because its day ends on schedule.
        {"hours that hold the early and the late trading", Rule, {"0400-2000"}, {},
         {{2, 400, 1945}, {3, 400, 1145}, {4, 400, 1945}},
         {{3, 400, "1010"}, {2, 1945, "0101"}, {3, 1145, "0001", Chart}, {3, 1145, "0000", Request},
          {4, 1945, "0101"}}, {Batch}, named, "15", nullptr, nullptr, "UTC", untold},
        // 16:45 + 0:15 = 17:00.
        {"the same with a day that the list ends at 17:00", Rule, {"0400-2000"},
         {{"hours of the 2nd", {{2, "0400-1700"}}, {}, {}, {}},
          {"a calendar with a short 2nd", {}, {}, {{2, 400, 1700}, {3, 400, 2000}}, {}}},
         {{2, 400, 1645}, {3, 400, 1945}}, {{2, 1645, "0101"}}, {Batch}, named, "15", nullptr, nullptr, "UTC", untold},
        // With the regular hours beside it such a session is all of the day, so a bar behind it is no late one.
        {"a bar behind hours that hold the whole day", Rule, {"0400-2000"}, {},
         {{2, 400, 1945}, {2, 2015, 2015}, {3, 400, 1945}}, {{2, 1945, "0100", Chart}, {2, 2015, "0000", Chart}},
         batch_and_live, named, "15", nullptr, nullptr, "UTC", untold, "0800-1200"},
        // The host calls the chart an extended one and tells no hours of such trading. Then a date ends with the last
        // late bar that came. One without late bars ends where the hours end, if a bar gets there.
        {"an extended chart whose hours nobody told", Rule, one, {},
         {{2, 400, 1945}, {3, 400, 1745}, {4, 800, 1145}, {7, 800, 1115}, {8, 800, 1145}},
         {{2, 400, "1000"}, {2, 1145, "0001"}, {2, 1945, "0100"}, {3, 1745, "0100"}, {4, 1145, "0101"},
          {7, 1115, "0001", Chart}, {7, 1115, "0000", Request}},
         {Batch}, named, "15", nullptr, nullptr, "UTC", untold},
        {"the same while it comes in", Rule, one, {}, late_with_the_feed, {{3, 1145, "0101"}, {3, 1945, "0000"}},
         {Live}, named, "15", nullptr, nullptr, "UTC", untold},
        // Where nobody told more, all of a date beside its hours is early or late, whatever the clock says.
        {"bars from 03:00 on and up to midnight", Rule, one, {},
         {{2, 300, 330}, {2, 800, 1145}, {2, 2200, 2345}, {3, 800, 1145}},
         {{2, 300, "1000"}, {2, 330, "0000"}, {2, 800, "0010"}, {2, 1145, "0001"}, {2, 2200, "0000"},
          {2, 2345, "0100"}, {3, 800, "1010"}}},
        {"late bars behind hours up to 22:00", Rule, {"0800-2200"}, {}, {{2, 800, 2245}, {3, 800, 2145}},
         {{2, 2145, "0001"}, {2, 2245, "0100"}, {3, 2145, "0101"}}},
    });
}

// The list ends days at 10:00: 09:45 + 0:15 = 10:00. It does not say when their
// late trading ends, so that keeps the end that the host told, 20:00.
bool short_days_with_late_bars() {
    const std::vector<Lists> listed{
        {"hours of the 2nd and the 3rd", {{2, "0800-1000"}, {3, "0800-1000"}}, {}, {}, {}},
        {"a calendar with a short 2nd and 3rd", {}, {},
         {{1, 800, 1200}, {2, 800, 1000}, {3, 800, 1000}, {4, 800, 1200}}, {}}};
    // Of a share in New York they end at 13:00, which is 18:00 UTC.
    const std::vector<Lists> listed_there{
        {"hours of the 2nd and the 3rd", {{2, "0930-1300"}, {3, "0930-1300"}}, {}, {}, {}},
        {"a calendar with a short 2nd and 3rd", {}, {},
         {{1, 1430, 2100}, {2, 1430, 1800}, {3, 1430, 1800}, {4, 1430, 2100}}, {}}};
    // One early bar on the 1st. Behind the end of the 3rd there is a late bar.
    const std::vector<Piece> thin{{1, 700, 700}, {1, 800, 1145}, {2, 800, 945}, {3, 800, 1000}, {4, 800, 1145}};
    const std::vector<Piece> full{{2, 400, 1745}, {3, 400, 1945}};
    return check_all({
        {"the bar at the listed end", Recorded, one, listed, thin,
         {{2, 945, "0001"}, {3, 945, "0001"}, {3, 1000, "0000"}}, {Batch}, named},
        {"the same of a share in New York, learned from the bars", Recorded, share_hours, listed_there,
         {{1, 1330, 1330}, {1, 1430, 2045}, {2, 1430, 1745}, {3, 1430, 1800}, {4, 1430, 2045}},
         {{2, 1745, "0001", Chart}, {3, 1745, "0001", Chart}, {3, 1800, "0000", Chart}},
         {Batch}, plain, "15", nullptr, nullptr, new_york, "0400-2000"},
        // Without a list the late bar at 10:00 looks like a regular one. Expectation corrected for the request:
        // 0001 -> 0000 twice, because its day ends on schedule, at 12:00.
        {"the same without a list", Rule, one, {}, thin,
         {{2, 945, "0001", Chart}, {2, 945, "0000", Request}, {3, 945, "0000"}, {3, 1000, "0001", Chart},
          {3, 1000, "0000", Request}}, {Batch}, named},
        {"the bar at the listed end as the final one", Rule, one, short_day,
         {{1, 400, 1945}, {2, 400, 945}}, {{2, 945, "0001", Chart}}, bar_runs, named},
        {"the same where nobody told the hours of late trading", Release, one, short_day,
         {{1, 400, 1145}, {1, 1200, 1945}, {2, 400, 945}}, {{2, 945, "0101", Chart}}, bar_runs},
        // 11:45 + 0:15 = 12:00, the usual end.
        {"the bar at the usual end", Rule, one, short_day, full, {{2, 1145, "0000"}}, {Batch}, either},
        {"the last late bar, before 20:00", Rule, one, short_day, full, {{2, 1745, "0000"}}, {Batch}, named},
        {"the same where nobody told the hours of late trading", Release, one, short_day, full,
         {{2, 1745, "0100", Chart}}},
        {"a request of the same", Rule, one, short_day, full, {{2, 1745, "0100", Request}}},
    });
}

// The calendar can open a date ahead of the hours, or end it behind them. What trades there is no early or late
// trading. So the date ends where the calendar says, and the chart is no extended one: the dates behind it end at 12:00
// as before. Main has no last bar on that date nor on any later one of the chart. Release 1.16.0 has them all.
bool days_that_a_calendar_makes_longer() {
    const auto calendar = [](const char* name, int from, int to) {
        return std::vector<Lists>{{name, {}, {}, {{1, 800, 1200}, {2, from, to}, {3, 800, 1200}, {4, 800, 1200}}, {}}};
    };
    const std::vector<Lists> whole_days{
        {"a calendar with days from 04:00 to 20:00", {}, {}, {{2, 400, 2000}, {3, 400, 2000}, {4, 400, 2000}}, {}}};
    const std::vector<Run> batch_and_live{Batch, Live};
    return check_all({
        {"a date that opens early", Rule, one, calendar("a calendar with the 2nd from 07:00", 700, 1200),
         {{1, 800, 1145}, {2, 700, 1145}, {3, 800, 1145}, {4, 800, 1145}},
         {{1, 1145, "0101"}, {2, 700, "1000"}, {2, 1145, "0101"}, {3, 1145, "0101"}, {4, 1145, "0101"}},
         batch_and_live},
        // 12:15 + 0:15 = 12:30. The regular word goes by the usual close.
        {"a date that ends late", Rule, one, calendar("a calendar with the 2nd up to 12:30", 800, 1230),
         {{1, 800, 1145}, {2, 800, 1215}, {3, 800, 1145}, {4, 800, 1145}},
         {{1, 1145, "0101"}, {2, 1145, "0000"}, {2, 1215, "0100"}, {3, 1145, "0101"}, {4, 1145, "0101"}},
         batch_and_live},
        // 11:00 + 3:00 = 14:00. On the 2nd no close cuts this bar at 12:00.
        {"a bar that goes on behind the usual close", Rule, one,
         calendar("a calendar with the 2nd up to 14:00", 800, 1400),
         {{1, 800, 1100}, {2, 800, 1100}, {3, 800, 1100}},
         {{1, 1100, "0101"}, {2, 800, "1010"}, {2, 1100, "0101"}, {3, 1100, "0101", Chart}},
         {Batch}, plain, "180"},
        // Days that have the early and the late trading whole end with it on a chart of any kind. But where nobody told
        // the hours of such trading they make no extended chart. Expectation corrected there for the print at 12:00:
        // 0000 -> 0101, because it is the last bar of its date.
        {"days with the early and the late trading", Rule, one, whole_days,
         {{2, 400, 1945}, {3, 800, 1200}, {4, 800, 1145}},
         {{2, 400, "1000"}, {2, 1145, "0000"}, {2, 1945, "0100"}, {4, 1145, "0000"}}, batch_and_live, either},
        {"a print at 12:00 on such a day", Rule, one, whole_days,
         {{2, 400, 1945}, {3, 800, 1200}, {4, 800, 1145}}, {{3, 1200, "0000", Chart}}, batch_and_live, named},
        {"the same where nobody told the hours", Release, one, whole_days,
         {{2, 400, 1945}, {3, 800, 1200}, {4, 800, 1145}}, {{3, 1200, "0101", Chart}}},
        // 19:30 + 0:15 = 19:45. Such a list is the timetable of the late trading as well, over history and live.
        {"such a day without its last late bar", Rule, one, whole_days,
         {{2, 400, 1945}, {3, 400, 1930}, {4, 400, 1945}}, {{2, 1945, "0100"}, {3, 1930, "0000"}, {4, 1945, "0100"}},
         batch_and_live, either},
    });
}

// Enters with the first bar of each day and closes with the last one, at their closes.
struct DayTrader final : source::PineStrategyHost {
    DayTrader() {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
    }
    // The dates in January on which each closed trade began and ended.
    std::string trades() const {
        std::string text;
        const auto date_of = [](Stamp ms) { return std::to_string((ms - at(1, 0)) / day + 1); };
        for (int i = 0; i < trade_count(); ++i)
            text += (i ? " " : "") + date_of(closed_trade_entry_time(i)) + '-' + date_of(closed_trade_exit_time(i));
        return text;
    }

private:
    void on_source_bar(const Bar&) override {
        if (session_isfirstbar_) strategy_entry("A", true);
        if (session_islastbar_) strategy_close("A");
    }
};

// A strategy that closes its trades with session.islastbar holds none over a night, as on release 1.16.0, also where a
// date opens at 07:00 or ends at 13:00. The calendar names such dates, or nobody does. On main the trade of the first
// one is held to the end of the data, and no other one begins. Hours of early and late trading that the host names
// change nothing as long as no bar shows that the chart has such trading.
bool trades_end_with_their_day() {
    const auto trades = [](const std::string& name, const std::vector<Piece>& dates, bool listed,
                           const std::string& extended_hours, const std::string& expected) {
        DayTrader host;
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session(one.front());
        std::vector<Bar> bars;
        std::vector<std::pair<Stamp, Stamp>> days;
        for (const auto& piece : dates) {
            days.emplace_back(at(piece.date, piece.from), at(piece.date, piece.to) + 15 * minute);
            for (Stamp open = days.back().first; open < days.back().second; open += 15 * minute)
                bars.push_back({100, 101, 99, 100, 1, open});
        }
        const bool taken = (extended_hours.empty() || host.set_syminfo_string("extended_hours", extended_hours.c_str()))
            && (!listed || host.set_symbol_calendar(days));
        if (taken) host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        const auto say = [&](const char* what) -> std::ostream& {
            return std::cerr << what << " trades that close with session.islastbar, " << name
                             << (listed ? ", by the calendar: " : ", nobody told: ");
        };
        if (!taken || !host.last_error().empty()) {
            say("NOT COMPARED") << "expected a run without an error, got " << (taken ? "" : "a refusal, ") << '\''
                                << host.last_error() << "'\n";
            return false;
        }
        if (host.trades() == expected) return true;
        say("FAIL") << "expected them on the dates " << expected << ", got " << host.trades() << '\n';
        return false;
    };
    const std::vector<Piece> ends_late{{1, 800, 1145}, {2, 800, 1245}, {3, 800, 1145}, {4, 800, 1145}};
    // Expectation corrected: 1-1 -> 1-1 2-2 and so on, because hours that the host names are no sign by themselves any
    // more. Recorded on TradingView: a date of a share in India went on behind them, one of more than 1,500, and each
    // date had its last bar. File made longer: 4 dates -> 24, because a file of fewer than twenty dates can't show that
    // such a date is an odd one.
    auto one_of_24 = ends_late;
    std::string each_date;
    for (int date = 1; date <= 24; ++date) {
        if (date > 4) one_of_24.push_back({date, 800, 1145});
        each_date += (date > 1 ? " " : "") + std::to_string(date) + '-' + std::to_string(date);
    }
    bool ok = trades("one of 24 ends late, with hours of late trading", one_of_24, false, "0400-2000", each_date);
    for (const bool listed : {true, false})
        for (const auto& [name, dates] : std::vector<std::pair<const char*, std::vector<Piece>>>{
                 {"one opens early", {{1, 800, 1145}, {2, 700, 1145}, {3, 800, 1145}, {4, 800, 1145}}},
                 {"one ends late", ends_late},
                 {"one opens early and one ends late",
                  {{1, 800, 1145}, {2, 700, 1145}, {3, 800, 1245}, {4, 800, 1145}}},
                 {"the first opens early and the last ends late",
                  {{1, 700, 1145}, {2, 800, 1145}, {3, 800, 1145}, {4, 800, 1245}}},
                 {"all open early", {{1, 700, 1145}, {2, 700, 1145}, {3, 700, 1145}, {4, 700, 1145}}}})
            ok &= trades(name, dates, listed, "", "1-1 2-2 3-3 4-4");
    return ok;
}

// Nobody tells the run that a date opens ahead of the hours or ends behind them. Bars that only join on to the hours on
// one side make their date longer. It ends with its last bar, and the other dates end at 12:00 as before. So it was on
// release 1.16.0. Main took the first bar beside the hours for early or late trading and had no last bar from there on.
bool dates_that_nobody_told() {
    const std::vector<Run> batch_and_live{Batch, Live};
    const std::vector<Piece> ends_late{{1, 800, 1145}, {2, 800, 1245}, {3, 800, 1145}, {4, 800, 1145}};
    // From a Monday to a Thursday, with one bar more on the Monday.
    const std::vector<Piece> thin_share{{7, 1415, 2045}, {8, 1430, 2045}, {9, 1430, 2045}, {10, 1430, 2045}};
    const std::vector<const char*> share{"0930-1600", "0930-1600:23456"};
    return check_all({
        {"nobody told, a date that opens early", Rule, one, none_or_another,
         {{1, 800, 1145}, {2, 700, 1145}, {3, 800, 1145}, {4, 800, 1145}},
         {{2, 700, "1000"}, {2, 800, "0010"}, {2, 1145, "0101"}, {3, 1145, "0101"}, {4, 1145, "0101"}},
         batch_and_live},
        // 12:45 + 0:15 = 13:00. The regular word stays with 12:00. Expectation corrected for the request:
        // 0000 -> 0100, because nobody told a later end than 12:00. So its bars tell it.
        {"nobody told, a date that ends late", Rule, one, none_or_another, ends_late,
         {{2, 1145, "0001"}, {2, 1200, "0000"}, {2, 1245, "0100"}, {3, 1145, "0101"}, {4, 1145, "0101"}}},
        // A live run has no next bar yet. That changes a flag on two bars alone, 11:45 and 12:45: it takes 12:00 for
        // the end of the date, and no later bar for another one.
        {"the same date while it comes in", Rule, one, none_or_another, ends_late,
         {{2, 1145, "0101"}, {2, 1200, "0000"}, {2, 1245, "0000"}, {3, 1145, "0101"}, {4, 1145, "0101"}}, {Live}},
        {"the first date opens early and the last one ends late", Rule, one, {},
         {{1, 700, 1145}, {2, 800, 1145}, {3, 800, 1245}},
         {{1, 700, "1000"}, {1, 1145, "0101"}, {2, 1145, "0101"}, {3, 1145, "0001"}, {3, 1245, "0100", Chart}}},
        {"every date opens early", Rule, one, {}, {{1, 700, 1145}, {2, 700, 1145}, {3, 700, 1145}},
         {{1, 1145, "0101"}, {2, 700, "1000"}, {2, 800, "0010"}, {2, 1145, "0101"}, {3, 1145, "0101"}},
         batch_and_live},
        // The hours open at 08:30. A bar of an hour from 08:00 on holds that opening.
        {"a bar that holds the opening", Rule, {"0830-1200"}, {},
         {{1, 800, 1100}, {2, 800, 1100}, {3, 800, 1100}},
         {{1, 1100, "0101"}, {2, 1100, "0101"}, {3, 1100, "0101", Chart}}, {Batch}, plain, "60"},
        // From 07:00 to 07:55 there are 55 minutes, up to the hours only five.
        {"an early opening with holes", Rule, one, {},
         {{1, 800, 1155}, {2, 700, 700}, {2, 710, 725}, {2, 740, 750}, {2, 800, 1155}, {3, 800, 1155}, {4, 800, 1155}},
         {{2, 700, "1000"}, {2, 1155, "0101"}, {3, 1155, "0101"}}, batch_and_live, plain, "5"},
        {"an evening alone on its date", Rule, one, {},
         {{1, 800, 1145}, {2, 1500, 1545}, {3, 800, 1145}, {4, 800, 1145}},
         {{2, 1500, "1000"}, {2, 1545, "0100", Chart}, {3, 1145, "0101"}, {4, 1145, "0101"}}},
        // Bar by bar nobody knows yet that 15:45 is the last one of that evening. The dates behind it end as before. A
        // live run has to hear that the 2nd is off by day.
        {"the same evening while it comes in", Rule, one, {{"a holiday on the 2nd", {}, {2}, {}, {}}},
         {{1, 800, 1145}, {2, 1500, 1545}, {3, 800, 1145}, {4, 800, 1145}},
         {{2, 1500, "1000"}, {2, 1545, "0000"}, {3, 1145, "0101"}, {4, 1145, "0101"}}, {Live}},
        // These look like early and late trading. But where nobody told its hours one odd bar looks the same, so they
        // are no sign of it. Expectations corrected: 0001 -> 0101 on the later dates, and 0000 -> 0100 for the last bar
        // on both sides of the hours, because each date ends with its last bar. So it was on release 1.16.0.
        {"bars on both sides of the hours", Release, one, {},
         {{1, 800, 1145}, {2, 700, 1245}, {3, 800, 1145}, {4, 800, 1145}},
         {{1, 1145, "0101"}, {2, 1145, "0001"}, {2, 1245, "0100", Chart}, {3, 1145, "0101"}, {4, 1145, "0101"}}},
        {"the same while they come in", Release, one, {},
         {{1, 800, 1145}, {2, 700, 1245}, {3, 800, 1145}, {4, 800, 1145}},
         {{2, 1145, "0101"}, {2, 1245, "0000"}, {3, 1145, "0101"}, {4, 1145, "0101"}}, {Live}},
        {"late trading up to 20:00", Release, one, {},
         {{1, 800, 1145}, {2, 800, 1945}, {3, 800, 1145}, {4, 800, 1145}},
         {{1, 1145, "0101"}, {2, 1945, "0100"}, {3, 1145, "0101"}, {4, 1145, "0101"}}},
        // Expectation corrected: 0100 -> 0000, because nobody told that such trading ends at 20:00.
        {"the same while it comes in", Rule, one, {},
         {{1, 800, 1145}, {2, 800, 1945}, {3, 800, 1145}, {4, 800, 1145}},
         {{1, 1145, "0101"}, {2, 1945, "0000"}, {3, 1145, "0101"}, {4, 1145, "0101"}}, {Live}},
        // From 12:00 to 15:00 there is no bar, and the one behind that lasts 15 minutes. The two ahead of the hours
        // reach from 05:00 to 06:15, and then nothing comes up to 08:00.
        {"a late bar apart from the hours", Release, one, {},
         {{1, 800, 1145}, {2, 800, 1145}, {2, 1500, 1500}, {3, 800, 1145}, {4, 800, 1145}},
         {{1, 1145, "0101"}, {3, 1145, "0101"}, {4, 1145, "0101"}}, batch_and_live},
        {"two early bars apart from the hours", Release, one, {},
         {{1, 800, 1145}, {2, 500, 500}, {2, 600, 600}, {2, 800, 1145}, {3, 800, 1145}},
         {{1, 1145, "0101"}, {2, 1145, "0101"}, {3, 1145, "0101"}}, batch_and_live},
        // In winter 09:30 to 16:00 in New York is 14:30 to 21:00 UTC. Where the host names the hours of early and late
        // trading, a bar at 09:15 on one date of four, right ahead of the opening, shows it for good. Where nobody
        // does, it only makes its date longer, in New York as in Toronto.
        {"one early bar of a share in New York", Recorded, share, {}, thin_share,
         {{7, 1415, "1000", Chart}, {7, 1430, "0010", Chart}, {7, 2045, "0001", Chart}, {8, 2045, "0001", Chart},
          {9, 2045, "0001", Chart}, {10, 2045, "0001", Chart}},
         batch_and_live, plain, "15", nullptr, nullptr, "America/New_York", "0400-2000"},
        {"the same bars where nobody told these hours", Rule, share, {}, thin_share,
         {{7, 1415, "1000", Chart}, {7, 1430, "0010", Chart}, {7, 2045, "0101", Chart}, {8, 2045, "0101", Chart},
          {9, 2045, "0101", Chart}, {10, 2045, "0101", Chart}},
         batch_and_live, plain, "15", nullptr, nullptr, "America/New_York"},
        {"the same bars in Toronto", Rule, share, {}, thin_share,
         {{7, 1415, "1000", Chart}, {7, 1430, "0010", Chart}, {7, 2045, "0101", Chart}, {8, 2045, "0101", Chart},
          {9, 2045, "0101", Chart}, {10, 2045, "0101", Chart}},
         batch_and_live, plain, "15", nullptr, nullptr, "America/Toronto"},
    });
}

// On a chart of hours an evening alone can end at 20:00, as late trading does. It has its first and its last bar all
// the same, and so have the dates behind it. Or the host names hours of early and late trading, and nobody says that
// the chart has it: then a bar beside the regular hours only makes its date longer, if it is an odd one. So it was on
// release 1.16.0, and so it is recorded on TradingView for an index and a share in India, for a few dates of more than
// 1,500. Where one date in twenty has such a bar the chart is one with such trading, also in a file of three dates.
bool evenings_alone_and_told_hours() {
    const auto told = [](const char* extended_hours, Row row) {
        row.extended_hours = extended_hours;
        return row;
    };
    // Files made longer: 4 dates -> 24, for a date that is to be an odd one.
    const auto up_to_the_24th = [](Row row) {
        for (int date = row.bars.back().date + 1; date <= 24; ++date) row.bars.push_back({date, 800, 1145});
        return row;
    };
    return check_all({
        {"an evening alone up to 20:00", Recorded, one, {},
         {{1, 800, 1100}, {2, 1800, 1900}, {3, 800, 1100}, {4, 800, 1100}},
         {{2, 1800, "1000", Chart}, {2, 1900, "0100", Chart}, {3, 1100, "0101", Chart}, {4, 1100, "0101", Chart}},
         {Batch}, plain, "60"},
        {"an evening of one bar, up to 20:00", Recorded, one, {},
         {{1, 800, 1100}, {2, 1900, 1900}, {3, 800, 1100}, {4, 800, 1100}},
         {{2, 1900, "1100", Chart}, {3, 1100, "0101", Chart}, {4, 1100, "0101", Chart}}, {Batch}, plain, "60"},
        // 12:15 + 0:15 = 12:30, where the told hours end.
        told("0745-1230", up_to_the_24th({"told hours, a date that goes on behind them", Recorded, one, {},
             {{1, 800, 1145}, {2, 800, 1000}, {2, 1215, 1315}, {3, 800, 1145}, {4, 800, 1145}},
             {{2, 1215, "0000", Chart}, {2, 1315, "0100", Chart}, {3, 1145, "0101", Chart},
              {4, 1145, "0101", Chart}}})),
        told("0745-1230", up_to_the_24th({"told hours, an evening alone behind them", Recorded, one, {},
             {{1, 800, 1145}, {2, 1500, 1545}, {3, 800, 1145}, {4, 800, 1145}},
             {{2, 1500, "1000", Chart}, {2, 1545, "0100", Chart}, {3, 1145, "0101", Chart},
              {4, 1145, "0101", Chart}}})),
        told("0745-1230", {"told hours, a date that ends with them", Rule, one, {},
             {{1, 800, 1145}, {2, 800, 1215}, {3, 800, 1145}, {4, 800, 1145}},
             {{2, 1215, "0100", Chart}, {3, 1145, "0001", Chart}, {4, 1145, "0001", Chart}}}),
        told("0745-1230", {"told hours, a bar that opens them", Rule, one, {},
             {{1, 800, 1145}, {2, 745, 1145}, {3, 800, 1145}},
             {{1, 1145, "0101", Chart}, {2, 745, "1000", Chart}, {2, 1145, "0001", Chart}, {3, 1145, "0001", Chart}}}),
        // Only bars in the told hours show that the chart has such trading. Those behind them make their dates longer.
        told("0745-1230", {"told hours, every date goes on behind them", Rule, one, {},
             {{1, 800, 1145}, {1, 1300, 1345}, {2, 800, 1145}, {2, 1300, 1345}, {3, 800, 1145}, {3, 1300, 1345}},
             {{1, 1345, "0100", Chart}, {2, 1145, "0001", Chart}, {2, 1345, "0100", Chart},
              {3, 1345, "0100", Chart}}}),
        // Nothing has shown the late trading before its last bar, and that lies behind 20:00.
        told("0745-2200", {"told hours up to ten in the evening", Rule, one, {},
             {{1, 800, 2145}, {2, 800, 1145}},
             {{1, 1945, "0000", Chart}, {1, 2145, "0100", Chart}, {2, 1145, "0001", Chart}}}),
    });
}

// Nobody tells the run when early and late trading begins and ends. Then each date ends with its last bar, whatever
// stands beside the hours, as on release 1.16.0, also where the list of trading days ends a date early. On main one odd
// bar took the last bar from every later date. A live run takes the close of the hours for that end, for it has no
// later bar yet. So there no late bar is the last one of its date, unless the end of such trading is told.
bool odd_bars_beside_the_hours() {
    const std::vector<Run> batch_and_live{Batch, Live};
    const std::vector<Piece> one_late{{1, 800, 1155}, {2, 800, 1155}, {2, 1215, 1215}, {3, 800, 1155}, {4, 800, 1155}};
    const std::vector<Piece> five_late{{1, 800, 1159}, {2, 800, 1159}, {2, 1210, 1214}, {3, 800, 1159}, {4, 800, 1159}};
    const std::vector<Piece> one_early{{1, 800, 1159}, {2, 752, 752}, {2, 800, 1159}, {3, 800, 1159}, {4, 800, 1159}};
    const std::vector<Piece> always_early{{1, 752, 752}, {1, 800, 1159}, {2, 752, 752}, {2, 800, 1159},
                                          {3, 752, 752}, {3, 800, 1159}};
    const std::vector<Piece> behind_the_list{{1, 800, 1145}, {2, 800, 945}, {2, 1230, 1230}, {3, 800, 1145},
                                             {4, 800, 1145}};
    const std::vector<Piece> always_late{{1, 800, 1945}, {2, 800, 1945}, {3, 800, 1945}};
    // The same bars, but the late ones of the 1st come with the feed: with such bars in its history no live run begins
    // where nobody told when that trading ends (docs/pages/live-surface.md).
    const std::vector<Piece> late_with_the_feed{{1, 800, 1145}, {1, 1200, 1945}, {2, 800, 1945}, {3, 800, 1945}};
    Row hours_told{"late trading on every date, its hours told", Rule, one, {}, always_late,
                   {{2, 1145, "0001", Chart}, {2, 1945, "0100", Chart}, {3, 1145, "0001", Chart}}, batch_and_live};
    hours_told.extended_hours = "0400-2000";
    // On a chart that the host calls a regular one, bar by bar: 11:45 reaches the end of the hours, and 19:45 the told
    // end of the late trading.
    Row regular_told = hours_told;
    regular_told.name = "the same on a regular chart while it comes in";
    regular_told.want = {{2, 1145, "0101", Chart}, {2, 1945, "0100", Chart}, {3, 1145, "0101", Chart}};
    regular_told.runs = {Live};
    regular_told.kinds = {"regular"};
    return check_all({
        {"a late bar of five minutes, a quarter of an hour behind the close", Release, one, {}, one_late,
         {{1, 1155, "0101"}, {2, 1155, "0001"}, {2, 1215, "0100", Chart}, {3, 1155, "0101"}, {4, 1155, "0101"}},
         {Batch}, plain, "5"},
        {"the same while it comes in", Release, one, {}, one_late,
         {{2, 1155, "0101"}, {2, 1215, "0000"}, {3, 1155, "0101"}, {4, 1155, "0101"}}, {Live}, plain, "5"},
        {"five late bars of a minute", Release, one, {}, five_late,
         {{2, 1159, "0001"}, {2, 1214, "0100", Chart}, {3, 1159, "0101"}, {4, 1159, "0101"}}, {Batch}, plain, "1"},
        {"the same while they come in", Release, one, {}, five_late,
         {{2, 1159, "0101"}, {2, 1214, "0000"}, {3, 1159, "0101"}, {4, 1159, "0101"}}, {Live}, plain, "1"},
        {"an early bar of a minute", Release, one, {}, one_early,
         {{2, 752, "1000"}, {2, 800, "0010"}, {2, 1159, "0101"}, {3, 1159, "0101"}, {4, 1159, "0101"}},
         batch_and_live, plain, "1"},
        {"an early bar of a minute on every date", Release, one, {}, always_early,
         {{1, 1159, "0101"}, {2, 752, "1000"}, {2, 1159, "0101"}, {3, 1159, "0101"}}, batch_and_live, plain, "1"},
        {"a late bar on a date that the list ends early", Release, one, short_day, behind_the_list,
         {{2, 945, "0001"}, {2, 1230, "0100", Chart}, {3, 1145, "0101"}, {4, 1145, "0101"}}},
        {"the same while it comes in", Release, one, short_day, behind_the_list,
         {{2, 945, "0101"}, {2, 1230, "0000"}, {3, 1145, "0101"}, {4, 1145, "0101"}}, {Live}},
        // Expectation corrected at 19:45 for the request's final bar and for the live run: 0100 -> 0000, because nobody
        // told that such trading ends at 20:00, and no later bar is known.
        {"late trading on every date", Release, one, {}, always_late,
         {{2, 1145, "0001"}, {2, 1945, "0100"}, {3, 1145, "0001"}, {3, 1945, "0100", Chart},
          {3, 1945, "0000", Request}}},
        {"the same while it comes in", Rule, one, {}, late_with_the_feed,
         {{2, 1145, "0101"}, {2, 1945, "0000"}, {3, 1145, "0101"}, {3, 1945, "0000"}}, {Live}},
        hours_told,
        regular_told,
    });
}

// A share in New York on the 23 weekdays of January, with bars beside its hours on some of them. One such date is an
// odd one: it ends with its last bar, and each other date with the last regular one, as on release 1.16.0. On main no
// date behind the odd bar has a last one, so a strategy that closes its trades there keeps one to the end of the data.
// Two such dates make the chart one with early and late trading, as the chart of a thin share can be on TradingView:
// there only a bar that reaches 20:00 ends a date. A kind that the host names holds, whatever bars the file has.
// The host names the hours of early and late trading: without them no bar can show it.
bool odd_dates_in_new_york() {
    // In winter 09:30 to 16:00 there is 14:30 to 21:00 UTC. The first of the month is a Tuesday.
    const auto month = [](int to, std::vector<Piece> pieces) {
        for (int date = 1; date <= 31; ++date)
            if (date % 7 < 5) pieces.push_back({date, 1430, to});
        std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) {
            return std::make_pair(a.date, a.from) < std::make_pair(b.date, b.from);
        });
        return pieces;
    };
    const std::vector<const char*> regular{"regular"}, untold_or_regular{"", "regular"};
    const std::vector<Lists> none_or_the_month{none, {"a calendar of the month", {}, {}, month(2100, {}), {}}};
    // 16:05 there is 21:05 UTC, 09:15 is 14:15 UTC.
    const auto one_late = month(2055, {{9, 2105, 2105}}), one_early = month(2045, {{9, 1415, 1415}});
    const auto two_early = month(2045, {{9, 1415, 1415}, {24, 1415, 1415}});
    return check_all({
        {"a late bar on one date of 23", Release, share_hours, none_or_the_month, one_late,
         {{8, 2055, "0101", Chart}, {9, 2055, "0001", Chart}, {9, 2105, "0100", Chart}, {10, 2055, "0101", Chart},
          {31, 2055, "0101", Chart}}, {Batch}, untold_or_regular, "5", nullptr, nullptr, new_york, "0400-2000"},
        // No bar has come behind the close yet when a live run has to tell.
        {"the same while it comes in", Release, share_hours, none_or_the_month, one_late,
         {{8, 2055, "0101"}, {9, 2055, "0101"}, {9, 2105, "0000"}, {10, 2055, "0101"}, {31, 2055, "0101"}},
         {Live}, regular, "5", nullptr, nullptr, new_york, "0400-2000"},
        {"an early bar on one date of 23", Release, share_hours, none_or_the_month, one_early,
         {{9, 1415, "1000", Chart}, {9, 1430, "0010", Chart}, {9, 2045, "0101", Chart}, {10, 2045, "0101", Chart},
          {31, 2045, "0101", Chart}}, {Batch}, untold_or_regular, "15", nullptr, nullptr, new_york, "0400-2000"},
        {"an early bar on two dates of 23", Rule, share_hours, none_or_the_month, two_early,
         {{8, 2045, "0101", Chart}, {9, 2045, "0001", Chart}, {10, 2045, "0001", Chart}, {31, 2045, "0001", Chart}},
         {Batch}, plain, "15", nullptr, nullptr, new_york, "0400-2000"},
        {"the same where the host calls the chart a regular one", Rule, share_hours, none_or_the_month, two_early,
         {{9, 2045, "0101", Chart}, {10, 2045, "0101", Chart}, {24, 2045, "0101", Chart}, {31, 2045, "0101", Chart}},
         {Batch, Live}, regular, "15", nullptr, nullptr, new_york, "0400-2000"},
    });
}

// One more bar at 12:00, exactly where the hours end: the print at the close.
bool print_at_the_close() {
    const std::vector<Piece> prints{{1, 800, 1200}, {2, 800, 1200}, {3, 800, 1200}};
    return check_all({
        {"the print", Release, one, {}, prints, {{2, 1200, "0101"}, {3, 1200, "0101", Chart}}},
        {"the bar before the print", Recorded, one, {}, prints, {{2, 1145, "0000"}, {3, 1145, "0000"}}},
        // The first bar that came is the first one, also when it is the print. On a
        // chart with early and late bars the bar at 12:00 is a late one instead.
        {"the print as the only bar of its day", Rule, one, {},
         {{1, 800, 1200}, {2, 1200, 1200}, {3, 800, 1200}}, {{2, 1200, "1111"}}},
        {"the same bar on a chart with early and late bars", Rule, one, {},
         {{1, 800, 1200}, {2, 1200, 1200}, {3, 800, 1200}}, {{2, 1200, "1000"}}, {Batch}, named},
        // A bar before the told early trading belongs to no session. So the bar at 12:00 is still the first one.
        {"the print behind a bar before the early trading", Rule, one, {},
         {{1, 800, 1145}, {2, 345, 345}, {2, 1200, 1200}, {3, 800, 1145}}, {{2, 345, "0000"}, {2, 1200, "1000"}},
         {Batch}, named},
        // Expectation corrected: 0000 -> 1000 and 1111 -> 0100, because where nobody told its hours such trading begins
        // with the date (docs/pages/live-surface.md). So the bar at 12:00 is a late one behind it and ends the date.
        {"the same where nobody told these hours", Rule, one, {},
         {{1, 800, 1145}, {2, 345, 345}, {2, 1200, 1200}, {3, 800, 1145}}, {{2, 345, "1000"}, {2, 1200, "0100"}}},
        // Hours that name no days hold for a Saturday as well, up to its print.
        {"a Saturday with a print", Rule, one, none_or_another,
         {{4, 800, 1200}, {5, 800, 1200}, {7, 800, 1200}}, {{5, 1145, "0000"}, {5, 1200, "0101"}}},
        {"the same Saturday on a chart with early and late bars", Rule, one, {},
         {{4, 800, 1200}, {5, 800, 1200}, {7, 800, 1200}}, {{5, 1145, "0001"}, {5, 1200, "0000"}}, {Batch}, named},
        // A live run does not know that a print will come. So the bar that reaches the end of the hours
        // has the flag (docs/pages/live-surface.md), as TradingView gives it while that bar still trades.
        {"live, the bar before the print", Rule, one, {},
         {{1, 800, 1200}, {2, 800, 1200}}, {{2, 1145, "0101"}}, {Live}},
        {"live, the print", Rule, one, {},
         {{1, 800, 1200}, {2, 800, 1200}}, {{2, 1200, "0000"}}, {Live}},
        // The prints of the days before are no late trading.
        {"live, the bar before the print, a day later", Rule, one, {}, prints, {{3, 1145, "0101"}}, {Live}},
        // At a listed end 10:00 is the print, where the date has its own hours.
        {"a print at the end of a date's own hours", Rule, one, {short_hours},
         {{2, 800, 1000}, {3, 800, 1145}}, {{2, 945, "0000"}, {2, 1000, "0101"}}},
        {"a bar after the end in a calendar", Rule, one, {short_calendar},
         {{2, 800, 1000}, {3, 800, 1145}}, {{2, 945, "0101"}, {2, 1000, "0000"}}},
    });
}

// Hours with a break from 09:00 to 10:00: 08:45 + 0:15 = 09:00 is the end of the
// first window, 10:15 + 0:15 = 10:30 lies inside the second.
bool hours_with_a_break() {
    const std::vector<Piece> full{{2, 800, 845}, {2, 1000, 1145}, {3, 800, 845}};
    const std::vector<Piece> one_part{{2, 800, 845}, {3, 800, 845}};
    const std::vector<Piece> inside{{2, 800, 845}, {2, 1000, 1015}, {3, 800, 845}};
    const std::vector<Piece> over_5th{{4, 800, 845}, {4, 1000, 1145}, {5, 800, 845}, {5, 1000, 1145},
                                      {7, 800, 845}};
    auto with_or_without_5th = none_or_another;
    with_or_without_5th.push_back({"a calendar with the 5th", {}, {}, {{4, 800, 1200}, {5, 800, 1200}, {7, 800, 1200}},
                                   {}});
    return check_all({
        {"the first and the last bar", Recorded, joined, {}, full, {{3, 800, "1010"}, {2, 1145, "0101"}}},
        {"the bars beside the break", Recorded, joined, {}, full, {{2, 845, "0000"}, {2, 1000, "0000"}}},
        // The bar of 10:00 begins to trade at 10:30.
        {"an hourly bar that opens in the break", Recorded, {"0800-0930U1030-1200"}, {},
         {{2, 800, 1100}, {3, 800, 1100}}, {{2, 1000, "0000"}}, {Batch}, plain, "60"},
        {"a stray bar in the break", Rule, joined, {},
         {{2, 800, 845}, {2, 915, 915}, {2, 1000, 1145}, {3, 800, 845}},
         {{2, 845, "0000"}, {2, 915, "0000"}, {2, 1000, "0000"}}},
        // Expectation corrected for the request in these two: 0101 -> 0000, because its day ends on schedule.
        {"the data stop at the break", Rule, joined, {}, one_part,
         {{2, 845, "0101", Chart}, {2, 845, "0000", Request}}},
        {"the data stop inside a window", Recorded, joined, {}, inside,
         {{2, 1015, "0101", Chart}, {2, 1015, "0000", Request}}},
        {"the data stop at the break, not in the list", Rule, joined, another, one_part, {{2, 845, "0000"}}},
        {"the data stop inside a window, not in the list", Rule, joined, another, inside, {{2, 1015, "0000"}}},
        {"the final bar, before the break", Rule, joined, {}, full, {{3, 845, "0000"}}, every_run},
        // Hourly bars from 08:00 on: 08:30 ends at 09:00, and both bars open the day.
        {"a first bar that the grid cuts, in a day of two bars", Recorded, {"0830-1000A0800"}, {},
         {{2, 830, 830}, {2, 900, 900}, {3, 830, 830}, {3, 900, 900}},
         {{2, 900, "1111"}, {3, 830, "1111"}}, {Batch}, plain, "60"},
        {"a first bar that the grid cuts, in a longer day", Recorded, {"0730-1000A0700U1100-1400"}, {},
         {{2, 730, 730}, {2, 800, 900}, {2, 1100, 1300}, {3, 730, 730}},
         {{2, 730, "1010"}, {2, 800, "1010"}, {2, 1300, "0101"}}, {Batch}, plain, "60"},
        // A comma starts a new session. Each of them ends on schedule.
        {"a comma, the bars of both sessions", Recorded, comma, {}, full,
         {{3, 800, "1010"}, {2, 845, "0101"}, {2, 1000, "1010"}, {2, 1145, "0101"}}},
        {"a comma, the data stop inside a session", Rule, comma, none_or_another, inside, {{2, 1015, "0000"}}},
        // The late trading and the print at the close belong to the second session.
        // The first one ends at 09:00, whatever comes behind it.
        {"a comma, a chart with early and late bars", Rule, comma, {},
         {{2, 400, 845}, {2, 1000, 1945}, {3, 400, 845}},
         {{2, 845, "0101"}, {2, 1000, "1010"}, {2, 1145, "0001"}}, {Batch}, either},
        {"a comma, a second session with only the print", Rule, comma, {},
         {{2, 800, 845}, {2, 1200, 1200}, {3, 800, 845}}, {{2, 845, "0101"}, {2, 1200, "1111"}}},
        {"a comma, only a late bar after the first session", Rule, comma, {},
         {{2, 800, 845}, {2, 1300, 1300}, {3, 800, 845}}, {{2, 845, "0101"}}, {Batch}, either},
        // Hours that name no days hold for a Saturday with bars as well, in both parts.
        {"a break, a Saturday", Rule, joined, with_or_without_5th, over_5th,
         {{5, 800, "1010"}, {5, 845, "0000"}, {5, 1000, "0000"}, {5, 1145, "0101"}, {7, 800, "1010"}}},
        {"a comma, a Saturday", Rule, comma, with_or_without_5th, over_5th,
         {{5, 800, "1010"}, {5, 845, "0101"}, {5, 1000, "1010"}, {5, 1145, "0101"}, {7, 800, "1010"}}},
    });
}

// From 17:00 to 16:00 of the next date: 15:45 is 3945 here, and 15:45 + 0:15 = 16:00.
// Hours that go on into the next date have no early or late trading, whatever
// the host calls the session.
bool nights_and_whole_days() {
    const std::vector<const char*> night{"1700-1600"}, night_and_day{"1800-0200U0900-1100"};
    const std::vector<Piece> full{{1, 1700, 3945}, {2, 1700, 3945}};
    const std::vector<Piece> short_night{{1, 1700, 3045}, {2, 1700, 3945}};
    return check_all({
        {"a night, the first and the last bar", Recorded, night, {}, full, {{2, 1700, "1010"}, {1, 3945, "0101"}}},
        {"a night, the bars at midnight", Recorded, night, {}, full, {{1, 2345, "0000"}, {1, 2400, "0000"}}},
        // Expectation corrected for the request, here, for the short night and day and around the clock:
        // 0101 -> 0000, because its day ends on schedule.
        {"a night that ends early", Rule, night, {}, short_night,
         {{1, 3045, "0101", Chart}, {1, 3045, "0000", Request}}, {Batch}, either},
        {"a night that ends early, not in the list", Rule, night, another, short_night, {{1, 3045, "0000"}}},
        // 16:45 + 0:15 = 17:00, where the next session opens.
        {"from 17:00 to 17:00", Recorded, {"1700-1700"}, {},
         {{1, 1700, 4045}, {2, 1700, 4045}}, {{1, 4045, "0101"}, {2, 1700, "1010"}}},
        // 01:45 + 0:15 = 02:00 ends the night, 10:45 + 0:15 = 11:00 the day.
        {"a night and a day joined by U", Recorded, night_and_day, {},
         {{1, 1800, 2545}, {2, 900, 1045}, {2, 1800, 2545}},
         {{1, 2545, "0000"}, {2, 900, "0000"}, {2, 1045, "0101"}, {2, 1800, "1010"}}, {Batch}, either},
        {"a day without its night", Recorded, night_and_day, {},
         {{1, 1800, 2545}, {2, 900, 1045}, {3, 900, 1045}}, {{3, 900, "1010"}}, {Batch}, either},
        // The session of the 2nd ends at 10:05, inside the bar of 10:00.
        {"a night and a day that end early", Recorded, night_and_day, {},
         {{1, 1800, 2545}, {2, 900, 1000}, {2, 1800, 2545}},
         {{2, 1000, "0101", Chart}, {2, 1000, "0000", Request}}, {Batch}, either},
        {"a night and a day that end early, listed", Recorded, night_and_day,
         {{"hours of the 2nd", {{2, "1800F-0200U0900-1005"}}, {}, {}, {}},
          {"a calendar with a short 2nd", {}, {}, {{1, 1800, 3405}, {2, 1800, 3500}}, {}}},
         {{1, 1800, 2545}, {2, 900, 1000}, {2, 1800, 2545}}, {{2, 1000, "0101"}}, {Batch}, either},
        {"Friday's night goes on with Monday", Rule, {"1800-0200U0900-1100:23456"}, {},
         {{4, 900, 1045}, {4, 1800, 2545}, {7, 900, 1045}, {7, 1800, 1800}},
         {{4, 1800, "1010"}, {4, 2545, "0000"}, {7, 900, "0000"}, {7, 1045, "0101"}}},
        // A comma makes a session of each part. A Saturday with bars has both, and so has its evening.
        {"a night and a day apart, a Saturday", Rule, {"1800-0200,0900-1100"},
         {none, {"a calendar with the 5th", {}, {}, {{3, 1800, 3500}, {4, 1800, 3500}, {5, 1800, 5900}}, {}}},
         {{3, 1800, 2545}, {4, 900, 1045}, {4, 1800, 2545}, {5, 900, 1045}, {5, 1800, 2545}, {7, 900, 1045}},
         {{4, 1800, "1010"}, {4, 2545, "0101"}, {5, 900, "1010"}, {5, 1045, "0101"}, {5, 1800, "1010"},
          {5, 2545, "0101"}, {7, 900, "1010"}}},
        // 23:45 + 0:15 = 24:00.
        {"around the clock", Recorded, {"24x7"}, {},
         {{2, 0, 2345}, {3, 0, 2345}}, {{3, 0, "1010"}, {2, 2345, "0101"}, {3, 2345, "0101"}}, {Batch}, either},
        // Where the hours never close, the next bar tells the chart nothing. Expectation corrected for the chart:
        // 0101 -> 0000, because it is recorded now: on a coin's chart of 60 minutes none of 12 dates that fell silent
        // between 12:00 and 21:00 has a last bar. Main and release 1.16.0 give 0101 to the bar of 21:00 below.
        {"around the clock, an early end", Recorded, {"24x7"}, {},
         {{2, 0, 1145}, {3, 0, 2345}}, {{2, 1145, "0000"}, {3, 0, "1010"}, {3, 2345, "0101"}}, {Batch}, either},
        // A live run takes no bars with a gap between them, but trades.
        {"around the clock, silent from 22:00 on", Recorded, {"24x7", "0000-0000:1234567"}, {},
         {{2, 0, 2300}, {3, 0, 2100}, {4, 0, 2300}},
         {{3, 2000, "0000"}, {3, 2100, "0000"}, {4, 0, "1010"}, {4, 2300, "0101"}},
         {Batch, Forming, Trades}, plain, "60"},
        // 23:55 + 0:07 and 20:00 + 5:00 go on behind midnight, which cuts these bars.
        {"around the clock, bars of 7 minutes", Rule, {"24x7"}, {},
         {{2, 0, 2355}, {3, 0, 1154}, {4, 0, 2355}},
         {{2, 2348, "0000"}, {2, 2355, "0101"}, {3, 1154, "0000"}, {4, 2355, "0101", Chart}}, {Batch}, either, "7"},
        {"around the clock, bars of 300 minutes", Rule, {"24x7"}, {},
         {{2, 0, 2000}, {3, 0, 1000}, {4, 0, 2000}},
         {{2, 1500, "0000"}, {2, 2000, "0101"}, {3, 1000, "0000"}, {4, 2000, "0101", Chart}}, {Batch}, either, "300"},
        // These hours never close either, but their day ends at 17:00: 16:00 + 1:00 = 17:00.
        {"every day from 17:00 to 17:00", Rule, {"1700-1700:1234567"}, {},
         {{1, 1700, 4000}, {2, 1700, 3000}, {3, 1700, 4000}},
         {{1, 4000, "0101"}, {2, 1700, "1010"}, {2, 3000, "0000"}, {3, 1700, "1010"}, {3, 4000, "0101"}},
         {Batch}, plain, "60"},
        // Friday ends at 10:00: 09:45 + 0:15 = 10:00.
        {"a weekday with hours of its own", Rule, {"0800-1200:2345|0800-1000:6"}, {},
         {{3, 800, 1145}, {4, 800, 945}}, {{3, 1145, "0101"}, {4, 945, "0101"}}},
        {"a chart of days", Rule, one, {},
         {{2, 800, 800}, {3, 800, 800}}, {{2, 800, "1111"}}, {Batch}, plain, "D"},
        {"a chart of 1,440 minutes", Rule, one, {},
         {{2, 800, 800}, {3, 800, 800}}, {{2, 800, "1111", Chart}}, {Batch}, plain, "1440"},
    });
}

// Thursday the 3rd is a holiday with trading. Its bars count to Friday, but in
// one window they are a session of their own.
bool traded_holidays() {
    const Lists holiday{"a holiday on the 3rd", {}, {3}, {}, {}};
    // The holiday and Friday in one row, from Wednesday 17:00 to Friday 16:00.
    const Lists with_calendar{"a holiday and a calendar", {}, {3}, {{1, 1700, 4000}, {2, 1700, 6400}}, {}};
    const Lists with_daily{"a holiday and a daily feed", {}, {3}, {}, {{1, 1700, 4000}, {2, 1700, 6400}}};
    // The same rows, and nobody says that the 3rd is a holiday.
    const Lists only_calendar{"a calendar alone", {}, {}, {{1, 1700, 4000}, {2, 1700, 6400}}, {}};
    // A bar of the chart's daily feed reaches up to the next one, so one more stands behind them.
    const Lists only_daily{"a daily feed alone", {}, {}, {}, {{1, 1700, 4000}, {2, 1700, 6400}, {4, 1700, 4000}}};
    const std::vector<const char*> night{"1700-1600"};
    const std::vector<Piece> nights{{1, 1700, 3945}, {2, 1700, 3945}, {3, 1700, 3945}};
    // A night from 18:00 to 02:00 and a day from 09:00 to 11:00.
    const std::vector<Piece> parts{{1, 1800, 2545}, {2, 900, 1045}, {2, 1800, 2545}, {3, 900, 1045},
                                   {3, 1800, 2545}, {4, 900, 1045}};
    const std::vector<const char*> joined_night{"1800F-0200U0900-1100:23456"};
    return check_all({
        {"the first bar of the holiday", Rule, night, {holiday}, nights, {{2, 1700, "1010"}}},
        {"the holiday's bar at the usual end", Rule, night, {holiday}, nights, {{2, 3945, "0101"}}},
        // The list has no end for a holiday, so the next bar tells the chart. Expectation corrected for the
        // request: 0101 -> 0000, because its day ends on schedule.
        {"a holiday that ends early", Rule, night, {holiday}, {{1, 1700, 3945}, {2, 1700, 3045}, {3, 1700, 3945}},
         {{2, 3045, "0101", Chart}, {2, 3045, "0000", Request}}},
        {"the first bar after the holiday", Recorded, night, {holiday}, nights, {{3, 1700, "1010"}}},
        {"the first bar after the holiday, both in one day", Recorded, night,
         {with_calendar, with_daily, only_calendar, only_daily}, nights, {{3, 1700, "1010"}}},
        // The same where the holiday closes at the opening of Friday's session.
        {"the first bar after the holiday, from 17:00 to 17:00", Rule, {"1700-1700"},
         {{"a holiday and a calendar", {}, {3}, {{1, 1700, 4100}, {2, 1700, 6500}}, {}},
          {"a calendar alone", {}, {}, {{1, 1700, 4100}, {2, 1700, 6500}}, {}}},
         {{1, 1700, 4045}, {2, 1700, 4045}, {3, 1700, 4045}}, {{3, 1700, "1010"}, {3, 1715, "0000"}}},
        // Joined by U, the evening after the holiday goes on with its session.
        {"joined by U, the evening after the holiday", Recorded, joined_night, {holiday}, parts,
         {{3, 1800, "0000"}}},
        {"joined by U, the holiday's last bar", Rule, joined_night, {holiday}, parts, {{3, 1045, "0000"}}},
        {"joined by U, the next date's last bar", Rule, joined_night, {holiday}, parts, {{4, 1045, "0101"}}},
        {"joined by U, by day", Rule, joined, {holiday},
         {{2, 800, 845}, {2, 1000, 1145}, {3, 800, 845}, {3, 1000, 1145}, {4, 800, 845}},
         {{3, 800, "1010"}, {3, 1145, "0101"}, {4, 800, "1010"}}},
        {"a comma, every window of the holiday", Rule, {"1800-0200,0900-1100"}, {holiday}, parts,
         {{2, 1800, "1010"}, {2, 2545, "0101"}, {3, 900, "1010"}, {3, 1045, "0101"}, {3, 1800, "1010"}}},
        // Friday's own hours begin on Thursday evening, after the holiday.
        {"the next date has hours of its own", Rule, joined_night,
         {{"a holiday, and hours of the 4th", {{4, "1800F-0200U0900-1000"}}, {3}, {}, {}}}, parts,
         {{3, 1045, "0101"}, {3, 1800, "1010"}}},
    });
}

// Dates with hours of their own keep only these.
bool hours_of_single_dates() {
    const std::vector<Piece> full{{2, 800, 1145}, {3, 800, 1145}, {4, 800, 1145}};
    // From Sunday 17:00 to Monday 12:00, and from Monday 17:00 to Tuesday 16:00.
    const std::vector<Piece> two_nights{{3, 1700, 3945}, {6, 1700, 3545}, {7, 1700, 3945}, {8, 1700, 1700}};
    const std::vector<const char*> weekdays{"1700-1600:23456"};
    return check_all({
        // 10:45 + 0:15 = 11:00.
        {"hours from 09:00 to 11:00", Rule, one, {{"hours of the 3rd", {{3, "0900-1100"}}, {}, {}, {}}}, full,
         {{3, 800, "0000"}, {3, 900, "1010"}, {3, 1045, "0101"}}},
        {"the same beside a calendar", Rule, one,
         {{"hours of the 3rd and a calendar", {{3, "0900-1100"}}, {}, {{3, 800, 1000}}, {}}}, full,
         {{3, 945, "0000"}, {3, 1045, "0101"}}},
        {"a comma in the hours of the date", Rule, one,
         {{"hours of the 3rd", {{3, "0800-0900,1000-1100"}}, {}, {}, {}}},
         {{2, 800, 1145}, {3, 800, 845}, {3, 1000, 1045}, {4, 800, 1145}},
         {{3, 800, "1010"}, {3, 845, "0101"}, {3, 1000, "1010"}, {3, 1045, "0101"}}},
        // Monday the 7th is off, and Tuesday's own hours begin two days before
        // their date. 11:45 + 0:15 = 12:00 ends their first window.
        {"two nights apart", Rule, weekdays,
         {{"a holiday, and hours of the 8th", {{8, "1700F2-1200F1,1700-1600"}}, {7}, {}, {}}}, two_nights,
         {{6, 3545, "0101"}, {7, 1700, "1010"}, {7, 3945, "0101"}}},
        {"two nights joined by U", Rule, weekdays,
         {{"a holiday, and hours of the 8th", {{8, "1700F2-1200F1U1700-1600"}}, {7}, {}, {}}}, two_nights,
         {{6, 3545, "0000"}, {7, 1700, "0000"}, {7, 3945, "0101"}}},
    });
}

// The chart and a request each go by the bars, the list and the kind of their
// own symbol.
bool who_asks() {
    const std::vector<Piece> full{{2, 800, 1145}, {3, 800, 1145}};
    const Lists daily{"a daily feed with a short 3rd", {}, {}, {}, {{2, 800, 1200}, {3, 800, 1000}}};
    // Rows corrected: a request without a list doesn't learn from its next bar any more, so the day that a list
    // ends early tells here which list each of them goes by.
    return check_all({
        {"only the chart's symbol has a list", Rule, one, short_day, full,
         {{2, 945, "0101", Chart}, {2, 945, "0000", Request}, {2, 1145, "0000", Chart}, {2, 1145, "0101", Request}},
         {Batch}, plain, "15", &none},
        {"only the requested symbol has a list", Rule, one, {}, full,
         {{2, 945, "0000", Chart}, {2, 945, "0101", Request}, {2, 1145, "0101", Chart}, {2, 1145, "0000", Request}},
         {Batch}, plain, "15", &short_hours},
        {"only the requested symbol has late trading", Rule, one, {},
         {{2, 800, 1145}, {3, 800, 1145}}, {{3, 1145, "0101", Chart}, {3, 1145, "0001", Request}},
         {Batch}, plain, "15", nullptr, "extended"},
        // The daily bar of a requested symbol ends at 10:00: 09:45 + 0:15 = 10:00. Expectation corrected for the 2nd:
        // 0101 -> 0000, because its day ends on schedule, and its daily bar ends at 12:00.
        {"a daily feed of the requested symbol", Rule, one, {}, {{2, 800, 945}, {3, 800, 945}},
         {{2, 945, "0000", Request}, {3, 945, "0101", Request}}, {Batch}, plain, "15", &daily},
    });
}

// Hands over all bars of 15 minutes at once, or the first `known` and the others live.
bool feed(Reader& host, const std::vector<Bar>& bars, std::size_t known, Run run) {
    host.every_trade = run == Trades;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(one.front());
    if (run != Batch) return stream(host, bars, known, "15", bars.back().timestamp + 15 * minute);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    return host.last_run_status() == 0;
}

// The flags of a bar are worked out when the script first reads one, and once.
// An early bar makes the chart an extended one, read or not. The run's final bar
// keeps its flags after the run.
bool worked_out_when_read() {
    struct Case {
        const char* name;
        int opens;         // the 2nd: from here to 11:45. The 3rd: from 08:00 to 11:45.
        Stamp reads_from;  // the first bar that the script reads
        int worked_out;
        const char* final_bar;
        const char* extended_hours = "";  // of early and late trading, if the host names them
    };
    const Stamp final_bar = at(3, 1145);
    bool ok = true;
    for (const auto& row : {
             Case{"no bar read", 800, final_bar + 1, 0, "0101"},
             // From 08:00 to 12:00 there are 4 * 4 = 16 bars a day, 2 * 16 = 32.
             Case{"every bar read", 800, 0, 32, "0101"},
             // The bar at 04:00 and the final one. 11:45 + 0:15 = 12:00 ends the
             // regular hours alone.
             Case{"the final bar read, early bars the day before", 400, final_bar, 2, "0001", "0400-2000"},
             // No bar can show early trading whose hours nobody told. The first one is worked out for a warning alone.
             Case{"the same where nobody told these hours", 400, final_bar, 2, "0101"}}) {
        for (const bool live : {false, true}) {
            std::vector<Bar> bars;
            for (Stamp open = at(2, row.opens); open <= at(2, 1145); open += 15 * minute)
                bars.push_back({100, 100, 100, 100, 1, open});
            const auto known = bars.size();
            for (Stamp open = at(3, 800); open <= final_bar; open += 15 * minute)
                bars.push_back({100, 100, 100, 100, 1, open});
            Reader host;
            host.reads_from = row.reads_from;
            const bool told = !*row.extended_hours || host.set_syminfo_string("extended_hours", row.extended_hours);
            const bool ran = feed(host, bars, known, live ? Live : Batch) && told;
            const auto during = host.chart.empty() ? row.final_bar : host.chart.back().flags;
            const auto after = host.flags();
            if (ran && host.worked_out == row.worked_out && during == row.final_bar && after == row.final_bar)
                continue;
            std::cerr << "FAIL " << row.name << (live ? " [live]" : " [batch]") << ": expected " << row.worked_out
                      << " bars worked out and the final bar " << row.final_bar << ", got " << host.worked_out
                      << " and " << during << ", after the run " << after << ", '" << host.last_error() << "'\n";
            ok = false;
        }
    }
    return ok;
}

// A flag does not depend on when the script reads it. Each case reads at some of
// its calculations only, and gets there what a script gets that reads at all of
// them. A request of the chart's own symbol runs before the chart's new bar and
// still reads the flags of the bar that it stands on.
bool read_late() {
    struct Case {
        const char* name;
        Reader::Reads reads;
        Run run;
        int least;  // readings of each of these bars
        std::vector<Want> want;
    };
    // 16 bars on the 2nd and on the 4th. The 3rd has 8 and stops early: 09:45 + 0:15 =
    // 10:00 lies inside the hours, so only a run that knows the bar after it learns the
    // end. A run that gets its live bars whole refuses such a gap; its 3rd has 16 too.
    const auto bars_of = [](Run run) {
        std::vector<Bar> bars;
        for (const auto& piece : {Piece{2, 800, 1145}, Piece{3, 800, run == Live ? 1145 : 945}, Piece{4, 800, 1145}})
            for (Stamp open = at(piece.date, piece.from); open <= at(piece.date, piece.to); open += 15 * minute)
                bars.push_back({100, 101, 99, 100, 1, open});
        return bars;
    };
    // The bars 0, 3, 6 and so on. The 2nd ends with bar 15 and the 4th begins with bar
    // 24. On the 3rd the first bar read is bar 18, and it is not the first of its day.
    const std::vector<Want> thirds{{2, 1145, "0101"}, {3, 830, "0000"}, {4, 800, "1010"}};
    // With 16 bars on the 3rd the 4th begins with bar 32, and bar 33 is the first one read.
    const std::vector<Want> live_thirds{{2, 1145, "0101"}, {3, 830, "0000"}, {4, 815, "0000"}};
    bool ok = true;
    for (const auto& row : {
             // Expectation corrected for the 4th at 08:00: 0101 -> 1010. A request reads the
             // flags of its own bar (docs/pages/mtf.md), and this one opens its day. The flags
             // of the 3rd's last bar, 0101, belong to that bar alone.
             // Expectation corrected for the 3rd at 09:45: 0101 -> 0000, because a requested day ends
             // on schedule, at 12:00.
             Case{"in a request alone", Reader::None, Batch, 1, {{3, 945, "0000"}, {4, 800, "1010"}}},
             Case{"in a request alone", Reader::None, Live, 1, {{3, 1145, "0101"}, {4, 800, "1010"}}},
             // The script buys at the open and sells at once. The bar has a calculation
             // after each of the two fills and one at its close.
             Case{"after a bar's second fill", Reader::Later, Batch, 2, {{3, 800, "1010"}, {3, 945, "0101"}}},
             Case{"at a bar's second trade", Reader::Later, Trades, 2, {{3, 800, "1010"}, {3, 945, "0000"}}},
             Case{"at every third bar", Reader::Third, Batch, 1, thirds},
             Case{"at every third bar", Reader::Third, Live, 1, live_thirds}}) {
        const bool in_request = row.reads == Reader::None;
        const auto bars = bars_of(row.run);
        Reader every, late;
        late.reads = row.reads;
        bool ran = true;
        for (auto* host : {&every, &late}) {
            host->asks_itself = in_request;
            if (row.reads == Reader::Later && row.run == Batch) {
                source::PineStrategyConfig config;
                config.calc_on_order_fills = true;
                host->configure_pine_strategy(config);
                host->buys = {at(2, 1145), at(3, 930)};
            }
            ran = feed(*host, bars, 16, row.run) && host->last_error().empty() && ran;
        }
        const auto say = [&](const char* what) -> std::ostream& {
            return std::cerr << what << " read " << row.name << " [" << name_of(row.run) << "]: ";
        };
        if (!ran) {
            say("NOT COMPARED") << "expected two runs without an error, got '" << every.last_error() << "' and '"
                                << late.last_error() << "'\n";
            ok = false;
            continue;
        }
        const auto& looks = in_request ? late.request : late.chart;
        const auto wanted = [&](Stamp open) {
            std::string flags;
            for (const auto& look : in_request ? every.request : every.chart)
                if (look.open == open) flags = look.flags;
            return flags;
        };
        for (const auto& look : looks) {
            if (look.flags == wanted(look.open)) continue;
            const auto minutes = (look.open - at(1, 0)) / minute;
            say("FAIL") << minutes / 1440 + 1 << " January, " << minutes / 60 % 24 * 100 + minutes % 60
                        << ": expected " << wanted(look.open) << " as with every calculation read, got "
                        << look.flags << '\n';
            ok = false;
        }
        for (const auto& want : row.want) {
            const auto open = at(want.date, want.clock);
            const auto seen = std::count_if(looks.begin(), looks.end(),
                                            [&](const auto& look) { return look.open == open; });
            if (seen >= row.least && wanted(open) == want.flags) continue;
            say("FAIL") << want.date << " January, " << want.clock << ": expected " << want.flags << " in "
                        << row.least << " or more readings, got " << wanted(open) << " in " << seen << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = one_window();
    ok &= early_and_late_bars();
    ok &= short_days_with_late_bars();
    ok &= days_that_a_calendar_makes_longer();
    ok &= trades_end_with_their_day();
    ok &= dates_that_nobody_told();
    ok &= evenings_alone_and_told_hours();
    ok &= odd_bars_beside_the_hours();
    ok &= odd_dates_in_new_york();
    ok &= print_at_the_close();
    ok &= hours_with_a_break();
    ok &= nights_and_whole_days();
    ok &= traded_holidays();
    ok &= hours_of_single_dates();
    ok &= who_asks();
    ok &= worked_out_when_read();
    ok &= read_late();
    return ok ? 0 : 1;
}
