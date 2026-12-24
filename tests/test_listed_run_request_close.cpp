#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A chart bar shows the latest requested bar whose end isn't later than the chart
// bar's own end. A list of trading days gives the end of the days it names, and the
// usual hours give it on the others. Without a list the kind of the symbol says
// whether the last bar of a day that stops early ends that day.
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, quarter = 15 * minute, day = 96 * quarter;

// January 2030: the 1st is a Tuesday, the 14th a Monday. The 32nd is 1 February.
constexpr Stamp at(int date, int clock) {
    return 1'893'456'000'000 + (date - 1) * day + (clock / 100 * 60 + clock % 100) * minute;
}

// Every kind of symbol. The last one isn't given, and pineforge.h says: default "crypto".
constexpr const char* kinds[]{"stock", "futures", "index", "fund", "forex", "cfd", "crypto", ""};

// Without a list these wait for the usual close. Every other kind ends a day with its last bar.
bool waits(const std::string& kind) {
    return kind.empty() || kind == "forex" || kind == "cfd" || kind == "crypto";
}

// What each request last gave, by the opening of the chart bar.
class Reader final : public source::PineStrategyHost {
public:
    std::vector<const char*> periods;
    bool lookahead = false, other_symbol = false;
    std::map<Stamp, std::array<double, 13>> reads;

private:
    std::array<double, 13> closes_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int site = 0;
        for (const char* period : periods)
            register_security_eval(site++, period, input_tf_, false, false);
        if (lookahead)
            for (const char* period : periods)
                register_security_eval(site++, period, input_tf_, true, false);
        if (other_symbol) register_security_eval(site, "B", "D", input_tf_, false, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        const auto index = static_cast<std::size_t>(site);
        if (complete || index >= periods.size()) closes_.at(index) = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads[bar.timestamp] = closes_; }
};

struct Hours {
    const char* text;
    int second_half, close;  // where the fifth bar of a full day opens, and the usual close
};

struct Feed {
    std::vector<Bar> chart, days;
    std::vector<Stamp> closes;  // of the days, by the usual hours
};

// Eight bars of 15 minutes a day. The 16th, the 25th, the 31st and the 46th stop after four,
// at 09:00. The 21st is a holiday without bars. The price counts the bars.
Feed feed_of(const Hours& hours) {
    Feed feed;
    for (const int date : {14, 15, 16, 17, 18, 22, 23, 24, 25, 28, 29, 30, 31, 32, 35, 36, 37, 38,
                           39, 42, 43, 44, 45, 46, 49}) {
        const bool short_day = date == 16 || date == 25 || date == 31 || date == 46;
        const double before = static_cast<double>(feed.chart.size());
        for (int i = 0; i < (short_day ? 4 : 8); ++i) {
            const double price = static_cast<double>(feed.chart.size() + 1);
            const Stamp open = i < 4 ? at(date, 800) + i * quarter
                                     : at(date, hours.second_half) + (i - 4) * quarter;
            feed.chart.push_back({price, price, price, price, 1, open});
        }
        const double last = static_cast<double>(feed.chart.size());
        feed.days.push_back({before + 1, last, before + 1, last, last - before, at(date, 800)});
        feed.closes.push_back(at(date, hours.close));
    }
    return feed;
}

// Requests may read from 31 December on, where January opens if the hours begin in the
// evening. A month or a week that began before that has no value, and by itself that day
// would be the date of the first chart bar.
void set_symbol(Reader& host, const char* hours, const char* kind) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.set_syminfo_type(kind);
    host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(0, 0)));
}

// The closes of the day, the week, the month, the two days and the two weeks that one chart
// bar reads. 0: none yet.
struct Want {
    std::size_t bar;
    std::array<double, 5> closes;
};
using Wants = std::vector<Want>;

// The days end with the bars 8, 16, 20, 28, 36 | 44, 52, 60, 64 | 72, 80, 88, 92, 100 |
// 108, 116, 124, 132, 140 | 148, 156, 164, 172, 176 | 184. A stroke is a weekend.
// The bars 93 to 100 are 1 February, so January ends with 92.
// Each year counts its trading dates in twos from the first one: a pair ends on the 14th, 16th,
// 18th, 23rd, 25th, 29th and 31st, then on 4, 6, 8, 12, 14 and 18 February. It counts its weeks
// in twos from the first Monday, the 7th: they end with 36, 100 and 176.
// Ending at 09:00, a short day shows with its own last bar.
const Wants with_last_bar{{20, {20, 0, 0, 20, 0}},      {36, {36, 36, 0, 36, 36}},
                          {64, {64, 64, 0, 64, 36}},    {92, {92, 64, 92, 92, 36}},
                          {100, {100, 100, 92, 92, 100}}, {176, {176, 176, 92, 172, 176}}};
// Ending at the usual close, it shows with the first bar of the next trading day: 16 + 4 = 20
// with bar 21, 60 + 4 = 64 with bar 65, 88 + 4 = 92 with bar 93, and 172 + 4 = 176 with bar 177.
const Wants with_next_day{{20, {16, 0, 0, 8, 0}},       {21, {20, 0, 0, 20, 0}},
                          {36, {36, 36, 0, 36, 36}},    {64, {60, 36, 0, 52, 36}},
                          {65, {64, 64, 0, 64, 36}},    {92, {88, 64, 0, 80, 36}},
                          {93, {92, 64, 92, 92, 36}},   {100, {100, 100, 92, 92, 100}},
                          {176, {172, 140, 92, 172, 100}}, {177, {176, 176, 92, 172, 176}}};
// The same without a list, where the 21st is a day like the others for a kind that waits: its pairs
// end on the 14th, 16th, 18th, 22nd, 24th, 28th and 30th, then on 1, 5, 7, 11, 13 and 15 February.
const Wants by_weekdays{{20, {16, 0, 0, 8, 0}},       {21, {20, 0, 0, 20, 0}},
                        {36, {36, 36, 0, 36, 36}},    {64, {60, 36, 0, 60, 36}},
                        {65, {64, 64, 0, 60, 36}},    {92, {88, 64, 0, 88, 36}},
                        {93, {92, 64, 92, 88, 36}},   {100, {100, 100, 92, 100, 100}},
                        {176, {172, 140, 92, 164, 100}}, {177, {176, 176, 92, 176, 176}}};
// Live from bar 89 on without a list. Only the next bar tells then that a short day is over.
const Wants told_by_data{{20, {20, 0, 0, 20, 0}},      {36, {36, 36, 0, 36, 36}},
                         {64, {64, 64, 0, 64, 36}},    {92, {88, 64, 0, 80, 36}},
                         {93, {92, 64, 92, 92, 36}},   {100, {100, 100, 92, 92, 100}},
                         {176, {172, 140, 92, 172, 100}}, {177, {176, 176, 92, 172, 176}}};
// With lookahead the first bar of a short day has the final closes.
const Wants with_first_bar{{17, {20, 36, 92, 20, 36}}, {61, {64, 64, 92, 64, 100}},
                           {89, {92, 100, 92, 92, 100}}};

enum class List { None, Holiday, ShortDays };
// Alone: the day, the week and the month without the other requests. The kernel steps those.
enum class Extra { None, Alone, Lookahead, OtherSymbol, Trades, Bars };

// The first `known` bars at once and the others live, finished or as one trade each. 0: a run
// over all bars.
bool play(Reader& host, const std::vector<Bar>& chart, const char* tf, std::size_t known = 0,
          bool finished = false) {
    if (known == 0) {
        host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
        return true;
    }
    const Stamp width = tf == std::string("1D") ? day : quarter;
    bool ok = host.stream_begin(chart.data(), static_cast<int>(known), tf, tf);
    for (std::size_t i = known; ok && i < chart.size(); ++i) {
        if (finished)
            ok = host.stream_push_bar(chart[i]);
        else
            ok = host.stream_push_tick({chart[i].timestamp, i, chart[i].close, 1})
                && host.stream_advance_time(chart[i].timestamp + width);
    }
    return ok && host.stream_end(false);
}

bool ran(Reader& host, const char* name, const char* hours, const char* kind, bool ok, std::size_t bars) {
    if (ok && host.last_run_status() == 0 && host.last_error().empty() && host.reads.size() == bars)
        return true;
    std::cerr << "NOT COMPARED " << name << " [" << hours << "; " << kind << "]: expected " << bars
              << " bars and no error, got " << (ok ? "" : "a refusal, ") << host.reads.size()
              << " bars and '" << host.last_error() << "'\n";
    return false;
}

bool check(const Hours& hours, const char* name, const char* kind, List list, const Wants& wants,
           Extra extra = Extra::None) {
    const Feed feed = feed_of(hours);
    const auto& chart = feed.chart;
    Reader host;
    host.periods = {"D", "W", "M"};
    if (extra != Extra::Alone) {
        host.periods.push_back("2D");
        host.periods.push_back("2W");
        // 1,440 minutes read like the day. Beside a break each window is a bar of its own.
        if (hours.second_half == 900) host.periods.push_back("1440");
    }
    host.lookahead = extra == Extra::Lookahead;
    host.other_symbol = extra == Extra::OtherSymbol;
    set_symbol(host, hours.text, kind);
    bool ok = list == List::None || host.add_session_holiday(20300121);
    if (list == List::ShortDays)
        for (const int date : {20300116, 20300125, 20300131, 20300215})
            ok = ok && host.add_session_correction(date, "0800-0900");
    // The list of the other symbol names the holiday alone.
    if (host.other_symbol)
        ok = ok && host.set_symbol_facts("B", "timezone", "UTC")
            && host.set_symbol_facts("B", "session", hours.text)
            && host.set_symbol_facts("B", "session_holidays", "20300121")
            && host.set_symbol_feed("B", "D", feed.days.data(), feed.closes.data(),
                                    static_cast<int>(feed.days.size()));
    // A live run takes no finished bar after a gap inside the usual hours, unless a list explains
    // it. With 92 bars known the last of them ends a short day.
    const std::size_t known = extra == Extra::Trades ? 88 : extra == Extra::Bars ? 92 : 0;
    ok = ok && play(host, chart, "15", known, extra == Extra::Bars);
    if (!ran(host, name, hours.text, kind, ok, chart.size())) return false;

    const auto compare = [&](const char* who, const Wants& rows, std::size_t first, std::size_t count) {
        for (const auto& want : rows) {
            const auto& got = host.reads.at(chart[want.bar - 1].timestamp);
            for (std::size_t i = 0; i < count; ++i) {
                const double close = want.closes[i < want.closes.size() ? i : 0];
                if (got[first + i] == close) continue;
                std::cerr << "FAIL " << name << " [" << hours.text << "; " << kind << "]: " << who
                          << host.periods[i] << " on bar " << want.bar << ": expected " << close
                          << ", got " << got[first + i] << '\n';
                ok = false;
            }
        }
    };
    const std::size_t count = host.periods.size();
    compare("", wants, 0, count);
    if (host.lookahead) compare("lookahead, ", with_first_bar, count, count);
    if (host.other_symbol) compare("the other symbol, ", with_next_day, count, 1);
    return ok;
}

// A chart of 15 minutes whose bars are joined from `parts` shorter ones each.
bool join(Reader& host, const std::vector<Bar>& chart, int parts) {
    std::vector<Bar> inputs;
    for (Bar bar : chart)
        for (int i = 0; i < parts; ++i, bar.timestamp += quarter / parts) inputs.push_back(bar);
    host.run(inputs.data(), static_cast<int>(inputs.size()), std::to_string(15 / parts), "15");
    return true;
}

// The close of one request on each bar of a chart with few bars, for every kind of symbol. The
// price counts the bars, and the list has one holiday.
bool few(const char* name, const char* period, const char* tf, const char* hours, int holiday,
         const std::vector<Stamp>& opens, const std::vector<double>& want, std::size_t known = 0,
         int parts = 1) {
    std::vector<Bar> chart;
    for (const Stamp open : opens) {
        const double price = static_cast<double>(chart.size() + 1);
        chart.push_back({price, price, price, price, 1, open});
    }
    bool same = true;
    for (const char* kind : kinds) {
        Reader host;
        host.periods = {period};
        set_symbol(host, hours, kind);
        const bool ok = host.add_session_holiday(holiday)
            && (parts > 1 ? join(host, chart, parts) : play(host, chart, tf, known));
        if (!ran(host, name, hours, kind, ok, chart.size())) {
            same = false;
            continue;
        }
        for (std::size_t i = 0; i < chart.size(); ++i) {
            const double got = host.reads.at(chart[i].timestamp)[0];
            if (got == want.at(i)) continue;
            std::cerr << "FAIL " << name << " [" << hours << "; " << kind << "]: " << period << " on bar "
                      << i + 1 << ": expected " << want[i] << ", got " << got << '\n';
            same = false;
        }
    }
    return same;
}

// The exchange's own daily bars beside a list of all trading days. These bars tell no close, and the
// list gives the last date of a period other hours than the usual ones. The period shows with that date's
// last bar. Before it, it would show the exchange's close from later on that date. The chart begins with
// the period.
struct Ends {
    const char* period;
    int begins, last;  // January's dates
};
bool beside_own_days(const Ends& row, int opens, int closes) {
    const auto& [period, begins, last] = row;
    constexpr const char* hours = "0800-1000:23456";
    std::vector<std::pair<Stamp, Stamp>> listed;
    std::vector<Bar> chart, days;
    std::size_t end = 0;  // the place of that date's last bar
    for (int date = begins; date <= 66; ++date) {
        if (date % 7 > 4) continue;  // a weekend
        const Stamp from = at(date, date == last ? opens : 800), until = at(date, date == last ? closes : 1000);
        listed.emplace_back(from, until);
        const double first = static_cast<double>(chart.size() + 1), second = first + 1;
        chart.push_back({first, first, first, first, 1, from});
        chart.push_back({second, second, second, second, 1, until - quarter});
        days.push_back({first, second, first, second, 2, from});
        if (date == last) end = chart.size() - 1;
    }
    Reader host;
    host.periods = {period};
    set_symbol(host, hours, "stock");
    bool ok = host.set_symbol_calendar(listed)
        && host.set_native_security_feed("D", days.data(), static_cast<int>(days.size()))
        && play(host, chart, "15");
    if (!ran(host, "beside the exchange's days", hours, "stock", ok, chart.size())) return false;
    for (const std::size_t i : {end - 1, end, end + 1}) {
        const double want = i < end ? 0 : chart[end].close, got = host.reads.at(chart[i].timestamp)[0];
        if (got == want) continue;
        std::cerr << "FAIL " << period << " beside the exchange's days, its last date open from " << opens << " to "
                  << closes << ": on bar " << i + 1 << " expected " << want << ", got " << got << '\n';
        ok = false;
    }
    return ok;
}

// A bar of an aggregator that is told no next input, and what the symbol lists.
struct Single {
    const char *target, *hours;
    Stamp last;                       // the input that reaches the close
    std::vector<std::int32_t> off;    // the holidays
    const char* short_day = nullptr;  // the hours of the 16th
    bool named = true;                // feed() is given both timeframes
};

bool ends_alone(const Single& row) {
    SymInfo symbol;
    symbol.timezone = "UTC";
    symbol.session = row.hours;
    symbol.session_holidays = row.off;
    if (row.short_day) symbol.session_corrections.emplace_back(20300116, row.short_day);
    const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
    TimeframeAggregator bars(row.target, "15", symbol.timezone, symbol.session, native_calendar::as_written);
    bool ok = true;
    for (const Stamp open : {row.last - quarter, row.last}) {
        const Bar input{1, 1, 1, 1, 1, open};
        const auto got = row.named ? bars.feed(input, std::nullopt, std::nullopt, "15", row.target)
                                   : bars.feed(input);
        if (got.is_complete == (open == row.last)) continue;
        std::cerr << "FAIL " << row.target << " [" << row.hours << "], the input at " << open
                  << ": expected the bar " << (got.is_complete ? "open, got it complete\n"
                                                               : "complete, got it open\n");
        ok = false;
    }
    // On a daily chart time_close tells the same end. session_time.hpp: "its last session
    // day's close on a daily-or-higher one".
    const Stamp told = timeframe_time_close(row.last, row.target, "", "", "D", symbol.timezone,
                                            symbol.session);
    if (told != row.last + quarter) {
        std::cerr << "FAIL time_close of " << row.target << " [" << row.hours << "]: expected "
                  << row.last + quarter << ", got " << told << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // Hours of one window, and hours with a break that name their days.
    for (const Hours& hours : {Hours{"0800-1000:23456", 900, 1000},
                               Hours{"0800-0900,0930-1030:23456", 930, 1030}}) {
        for (const char* kind : kinds)
            for (const Extra extra : {Extra::Alone, Extra::None}) {
                // The rule at the top. The first row and the last one are recorded on charts.
                ok &= check(hours, "short days that the list does not name", kind, List::Holiday, with_next_day, extra);
                ok &= check(hours, "short days that the list names", kind, List::ShortDays, with_last_bar, extra);
                ok &= check(hours, "no list", kind, List::None, waits(kind) ? by_weekdays : with_last_bar, extra);
            }
        // One kind that trades on an exchange, and one that is quoted.
        for (const char* kind : {"stock", "cfd"}) {
            ok &= check(hours, "beside lookahead", kind, List::Holiday, with_next_day, Extra::Lookahead);
            ok &= check(hours, "beside another symbol", kind, List::ShortDays, with_last_bar, Extra::OtherSymbol);
            ok &= check(hours, "live, short days that the list does not name", kind, List::Holiday, with_next_day,
                        Extra::Trades);
            ok &= check(hours, "live, short days that the list names", kind, List::ShortDays, with_last_bar,
                        Extra::Trades);
            ok &= check(hours, "live with finished bars", kind, List::ShortDays, with_last_bar, Extra::Bars);
            ok &= check(hours, "live, no list", kind, List::None, waits(kind) ? by_weekdays : told_by_data,
                        Extra::Trades);
        }
    }
    // Daily bars. The 17th is a holiday with trading, which opens the 18th on the evening of
    // the 16th: that bar ends its week all the same. The 25th has no bar and is in no list,
    // so its week ends at its usual close and shows with the next bar.
    ok &= few("a daily chart", "W", "1D", "1800-1700:23456", 20300117,
              {at(13, 1800), at(14, 1800), at(15, 1800), at(16, 1800), at(20, 1800),
               at(21, 1800), at(22, 1800), at(23, 1800), at(27, 1800)},
              {0, 0, 0, 4, 4, 4, 4, 4, 8});
    // Friday, the 18th, is off instead. Its trading opens Monday's bar on the evening of the
    // 17th, and that bar opens the next week. So the week before ends with Thursday's bar, and
    // the new one goes on after Monday's, also when the chart stops there.
    const std::vector<Stamp> friday_off{
        at(13, 1800), at(14, 1800), at(15, 1800), at(16, 1800), at(17, 1800),
        at(21, 1800), at(22, 1800), at(23, 1800), at(24, 1800), at(27, 1800)};
    ok &= few("a daily chart with a Friday off", "W", "1D", "1800-1700:23456", 20300118, friday_off,
              {0, 0, 0, 4, 4, 4, 4, 4, 9, 9});
    ok &= few("a daily chart that stops on that Monday", "W", "1D", "1800-1700:23456", 20300118,
              {friday_off.begin(), friday_off.begin() + 5}, {0, 0, 0, 4, 4});
    // The same with a month: the 30th is that holiday, and its bar opens the 31st.
    ok &= few("a month that opens its last day early", "M", "1D", "1800-1700:23456", 20300130,
              {at(27, 1800), at(28, 1800), at(29, 1800), at(31, 1800), at(34, 1800)}, {0, 0, 3, 3, 3});
    // As before: a day that begins at night ends with its last whole slot, 13:30 to 13:45.
    constexpr const char* night = "1500-0500,0845-1350:23456";
    // It is the chart's slot: a bar of five minutes would still fit behind it.
    for (const int parts : {1, 3})
        ok &= few(parts > 1 ? "hours that begin at night, from five minutes" : "hours that begin at night",
                  "W", "15", night, 20300201,
                  {at(16, 1500), at(17, 1315), at(17, 1330), at(17, 1500), at(18, 1315),
                   at(18, 1330), at(18, 1500), at(21, 1330)},
                  {0, 0, 0, 0, 0, 6, 6, 6}, 0, parts);
    // The rule at the top on such hours. The bar of 13:45 ends at 13:50, with its day. The 24th,
    // the 25th and the 30th have no bar and are in no list, so the first bar after them shows
    // the end. 1 February is off: the bar of the 31st ends its week, and the 31st and 4 February
    // are a pair, which ends with its own last bar.
    const std::vector<Stamp> gaps{at(23, 1345), at(29, 1345), at(31, 1345), at(35, 1345)};
    ok &= few("a week whose last days have no bar", "W", "15", night, 20300201, gaps, {0, 1, 3, 3});
    ok &= few("a pair whose second day has no bar", "2D", "15", night, 20300201, gaps, {0, 1, 2, 4});
    // A day in minutes: the 23rd stops after the bar of 10:00 and is in no list.
    ok &= few("a day in minutes that stops early", "1440", "15", night, 20300201,
              {at(23, 1000), at(24, 1345)}, {0, 2});
    // Three months whose last weekday, Friday 29 March, is a holiday: Thursday ends them. The
    // 87th is that Thursday, the 91st Monday 1 April. All at once, and live from the Thursday on.
    for (const std::size_t known : {std::size_t{0}, std::size_t{2}})
        ok &= few("three months that end on a holiday", "3M", "1D", "0800-1000:23456", 20300329,
                  {at(85, 800), at(86, 800), at(87, 800), at(91, 800), at(92, 800)}, {0, 0, 3, 3, 3}, known);
    // A live week whose Friday, 1 February, is a holiday.
    ok &= few("a live week that ends on a holiday", "W", "15", "0800-1000:23456", 20300201,
              {at(30, 945), at(31, 930), at(31, 945), at(35, 800), at(35, 815)}, {0, 0, 3, 3, 3}, 1);
    // The rule at the top for several days, weeks and months: they end with their last trading
    // day. The 16th, the week from the 14th and March have no bar and are in no list, so the
    // first bar after them shows the end. The 21st is off: the 17th and the 18th are a pair,
    // which ends with its own last bar.
    constexpr const char* whole = "0800-1000:23456";
    ok &= few("no bar on the second day", "2D", "15", whole, 20300121,
              {at(15, 800), at(15, 945), at(17, 800), at(17, 945), at(18, 800), at(18, 945)},
              {0, 0, 2, 2, 2, 6});
    ok &= few("no bar in the second week", "2W", "15", whole, 20300121,
              {at(7, 800), at(11, 945), at(22, 800), at(23, 800)}, {0, 0, 2, 2});
    ok &= few("no bar in the third month", "3M", "15", whole, 20300121,
              {at(2, 800), at(59, 945), at(91, 800)}, {0, 0, 2});
    // The rule at the top beside the exchange's own days: Friday, the 18th, ends a pair of weeks, and the 59th,
    // 28 February, a pair of months. They close early, or trade in the evening alone.
    for (const Ends& row : {Ends{"2W", 7, 18}, Ends{"2M", 1, 59}}) {
        ok &= beside_own_days(row, 800, 900);
        ok &= beside_own_days(row, 1800, 1900);
    }
    // Without a next input as well. timeframe.hpp: "when the calendar closes Friday, Thursday
    // completes the week", and an early close on the list "is that day's close". Weeks are
    // counted from the 7th, and 29 March is the last trading day of its quarter.
    for (const Single& row : {Single{"D", "0800-0900,0930-1030:23456", at(16, 845), {}, "0800-0900"},
                              Single{"2W", whole, at(17, 945), {20300118}},
                              Single{"2W", "1500-0500,0845-1345:23456", at(17, 1330), {20300118}},
                              Single{"3M", whole, at(87, 945), {20300329}},
                              Single{"2W", whole, at(11, 945),
                                     {20300114, 20300115, 20300116, 20300117, 20300118}, nullptr, false},
                              Single{"2W", "1500-0500,0845-1345:23456", at(11, 1330),
                                     {20300114, 20300115, 20300116, 20300117, 20300118}}})
        ok &= ends_alone(row);
    return ok ? 0 : 1;
}
