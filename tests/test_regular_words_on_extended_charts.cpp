#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

// The session words on a chart with early and late bars, from 04:00 to 20:00, whose symbol trades from
// 09:30 to 16:00. docs/pages/mtf.md: "For `extended`, set the hours to cover the chart's full session",
// with the regular ones beside them. session.ismarket and the _regular pair speak of the regular
// hours, ispremarket and ispostmarket of the trading before and behind them, isfirstbar and islastbar
// of all that the chart shows.
// Recorded on TradingView on 15 minutes: every word of the bars from 04:00 to 19:45, and of a short
// day, whose regular hours end at 13:00 and whose late trading runs from there to 17:00. On 60 minutes,
// recorded as well (tests/fixtures/session_windows of version 1.16.0), a bar is told by its
// opening. The one of 09:00, which holds the opening at 09:30, is out of the market, the first regular
// bar is that of 10:00 and the last one that of 15:00.
// 240 minutes, requests, days off and live runs follow the same rules. Dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 570, closes = 960, begins = 240, ends = 1200;  // in minutes from midnight UTC
constexpr Stamp at(int date, int minutes) {  // January 2030: the 1st is a Tuesday
    return 1'893'456'000'000 + ((date - 1) * Stamp{1440} + minutes) * 60'000;
}

// The 2nd is listed as a day off and trades all the same. The 3rd is listed as a short day: the regular
// hours end at 13:00, the late trading at 17:00.
constexpr int dates[]{1, 2, 3, 4, 7};
constexpr int day_off = 2, short_day = 3, short_closes = 780, short_ends = 1020;

enum Hours { Whole, WholeAlone, Regular };
constexpr const char* hours_names[]{"0400-2000 with regular_hours 0930-1600", "0400-2000 alone", "0930-1600"};
enum Lists { NoList, Dates, Calendar };
constexpr const char* list_names[]{"no list", "days off and short days", "a list of all trading days"};
enum Asks { Nothing, OwnSymbol, OtherSymbol };
constexpr const char* asks_names[]{"", ", \"60\" of the chart's symbol", ", \"60\" of another symbol"};

struct Row {
    Hours hours;
    Lists lists;
    int step;  // the chart's timeframe in minutes
    Asks asks = Nothing;
    bool live = false;
};

int end_of(Lists lists, int date) { return lists != NoList && date == short_day ? short_ends : ends; }

// M session.ismarket, P session.ispremarket, Q session.ispostmarket, F session.isfirstbar,
// L session.islastbar, f session.isfirstbar_regular, l session.islastbar_regular.
std::string expected(const Row& row, int date, int time, int step) {
    const int last = end_of(row.lists, date), regular_end = last == short_ends ? short_closes : closes;
    const bool regular = opens <= time && time < regular_end;
    const bool first_bar = time == begins, last_bar = time + step >= last;
    // With the whole hours alone nobody says when the regular ones are: every bar is in them.
    const bool alone = row.hours == WholeAlone;
    std::string words = alone || regular ? "M" : time < opens ? "P" : "Q";
    if (first_bar) words += 'F';
    if (last_bar) words += 'L';
    if (alone ? first_bar : regular && time - step < opens) words += 'f';
    if (alone ? last_bar : regular && time + step >= regular_end) words += 'l';
    return words;
}

class Reader final : public source::PineStrategyHost {
public:
    std::map<Stamp, std::string> chart, request;  // the words of each bar

    explicit Reader(Asks asks) : asks_(asks) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_ == OwnSymbol) register_security_eval(0, "60", input_tf_, false, false);
        if (asks_ == OtherSymbol) register_security_eval(0, "TEST:B", "60", input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { request[bar.timestamp] = words(bar.timestamp); }
    void on_source_bar(const Bar& bar) override { chart[bar.timestamp] = words(bar.timestamp); }

    // As the converter writes them.
    std::string words(Stamp open) const {
        const bool market = session_ismarket_;
        const auto &hours = syminfo_.session, &zone = syminfo_.timezone;
        std::string told = market ? "M" : "";
        if (!market && pine_session_ispremarket(hours, zone, open)) told += 'P';
        if (!market && pine_session_ispostmarket(hours, zone, open)) told += 'Q';
        if (session_isfirstbar_) told += 'F';
        if (session_islastbar_) told += 'L';
        if (session_isfirstbar_regular_) told += 'f';
        if (session_islastbar_regular_) told += 'l';
        return told;
    }

    const Asks asks_;
};

// The hours and the lists, for the chart or, with `other`, for the other symbol.
bool describe(Reader& host, const Row& row, bool other) {
    const char* const session = row.hours == Regular ? "0930-1600" : "0400-2000";
    const auto tell = [&](const char* name, const std::string& text) {
        return other ? host.set_symbol_facts("TEST:B", name, text) : host.set_syminfo_string(name, text);
    };
    bool ok = tell("session_kind", "extended");
    if (other) {
        ok = ok && tell("timezone", "UTC") && tell("session", session);
    } else {
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session(session);
        ok = ok && tell("tickerid", "TEST:A");
    }
    if (row.hours == Whole) ok = ok && tell("regular_hours", "0930-1600");
    if (row.lists == Dates)
        ok = ok && (other
            ? tell("session_holidays", "20300102") && tell("session_corrections", "20300103=0400-1700")
            : host.add_session_holiday(20300102) && host.add_session_correction(20300103, "0400-1700"));
    if (row.lists == Calendar) {
        std::vector<std::pair<Stamp, Stamp>> days;
        std::string text;
        for (const int date : dates) {
            if (date == day_off) continue;
            days.emplace_back(at(date, begins), at(date, end_of(Calendar, date)));
            text += (text.empty() ? "" : "\n") + std::to_string(days.back().first) + ','
                + std::to_string(days.back().second);
        }
        ok = ok && (other ? tell("session_calendar", text) : host.set_symbol_calendar(days));
    }
    return ok;
}

std::vector<Bar> bars_of(const Row& row, int step) {
    std::vector<Bar> bars;
    for (const int date : dates)
        for (int time = begins; time < end_of(row.lists, date); time += step)
            bars.push_back({10, 10, 10, 10, 1, at(date, time)});
    return bars;
}

bool check(const Row& row) {
    const std::string name = std::string("[") + hours_names[row.hours] + ", " + list_names[row.lists]
        + ", chart of " + std::to_string(row.step) + " minutes" + asks_names[row.asks]
        + (row.live ? ", live]" : "]");
    const auto bars = bars_of(row, row.step);
    const auto count = static_cast<int>(bars.size());
    Reader host(row.asks);
    bool ok = describe(host, row, false);
    if (row.asks == OtherSymbol) {
        const auto feed = bars_of(row, 60);
        std::vector<Stamp> over;
        for (const auto& bar : feed) over.push_back(bar.timestamp + 60 * 60'000);
        ok = ok && describe(host, row, true)
            && host.set_symbol_feed("TEST:B", "60", feed.data(), over.data(), static_cast<int>(feed.size()));
    }
    const std::string timeframe = std::to_string(row.step);
    if (ok && row.live) {
        const int known = (ends - begins) / row.step;  // the first day
        ok = host.stream_begin(bars.data(), known, timeframe, timeframe);
        for (int i = known; ok && i < count; ++i) {
            const Bar& bar = bars[static_cast<std::size_t>(i)];
            // A list of all trading days doesn't tell a live run that no bar is missing behind the short
            // day. There the feed says so (docs/pages/streaming.md).
            if (row.lists == Calendar) ok = host.stream_advance_time(bar.timestamp);
            ok = ok && host.stream_push_bar(bar);
        }
        ok = ok && host.stream_end(false);
    } else if (ok) {
        host.run(bars.data(), count, timeframe, timeframe);
    }
    if (!ok || host.last_run_status() != 0 || !host.last_error().empty()) {
        std::cerr << "NOT COMPARED " << name << ": expected a run over " << count << " bars without an error, got '"
                  << host.last_error() << "'\n";
        return false;
    }
    const auto compare = [&](const char* who, const std::map<Stamp, std::string>& read, int step) {
        std::size_t wrong = 0, asked = 0;
        std::string first;
        for (const int date : dates)
            for (int time = begins; time < end_of(row.lists, date); time += step) {
                ++asked;
                const auto want = expected(row, date, time, step);
                const auto found = read.find(at(date, time));
                const std::string got = found == read.end() ? "no such bar" : found->second;
                if (got == want || wrong++) continue;
                first = std::to_string(date) + " January, " + std::to_string(time / 60)
                    + (time % 60 < 10 ? ":0" : ":") + std::to_string(time % 60) + " expected " + want + ", got " + got;
            }
        if (!wrong && read.size() == asked) return;
        ok = false;
        std::cerr << "FAIL " << name << ' ' << who << ": " << wrong << " of " << asked << " bars, " << read.size()
                  << " bars read, first " << first << '\n';
    };
    compare("chart", host.chart, row.step);
    if (row.asks != Nothing) compare("request", host.request, 60);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Lists lists : {NoList, Dates, Calendar}) {
        for (const int step : {15, 60, 240}) {
            for (const Hours hours : {Whole, WholeAlone})
                for (const bool live : {false, true}) ok &= check({hours, lists, step, Nothing, live});
            // The same words come from the regular hours alone, with early and late bars beside them.
            if (lists == NoList) ok &= check({Regular, lists, step});
        }
        for (const Hours hours : {Whole, WholeAlone}) {
            for (const Asks asks : {OwnSymbol, OtherSymbol}) ok &= check({hours, lists, 15, asks});
            // A live run takes no bars of another symbol.
            ok &= check({hours, lists, 15, OwnSymbol, true});
        }
    }
    return ok ? 0 : 1;
}
