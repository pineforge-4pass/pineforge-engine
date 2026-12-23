#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <vector>

// A chart bar shows the latest requested bar whose end isn't later than the chart
// bar's own end. A list of trading days gives the end of the days it names, and the
// usual hours give it on the others. A run without any list has no timetable of a
// single day: there its data tell, for the kinds of symbol that trade on an exchange.
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, quarter = 15 * minute, day = 96 * quarter;

// January 2030: the 1st is a Tuesday, the 14th a Monday. The 32nd is 1 February.
constexpr Stamp at(int date, int clock) {
    return 1'893'456'000'000 + (date - 1) * day + (clock / 100 * 60 + clock % 100) * minute;
}

// What each request last gave, by the opening of the chart bar.
class Reader final : public source::PineStrategyHost {
public:
    std::vector<const char*> periods;
    bool lookahead = false, other_symbol = false;
    std::map<Stamp, std::array<double, 6>> reads;

private:
    std::array<double, 6> closes_{};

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
        if (complete || site > 2) closes_.at(static_cast<std::size_t>(site)) = bar.close;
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

// Eight bars of 15 minutes a day. The 16th, the 25th and the 31st stop after four, at
// 09:00. The 21st is a holiday without bars. The price counts the bars.
Feed feed_of(const Hours& hours) {
    Feed feed;
    for (const int date : {14, 15, 16, 17, 18, 22, 23, 24, 25, 28, 29, 30, 31, 32, 35}) {
        const bool short_day = date == 16 || date == 25 || date == 31;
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

// Requests may read from the 1st on. A month or a week that began before that has no value,
// and by itself that day would be the date of the first chart bar.
void set_symbol(Reader& host, const char* hours, const char* kind) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.set_syminfo_type(kind);
    host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(at(1, 0)));
}

// The closes of the day, the week and the month that one chart bar reads. 0: none yet.
struct Want {
    std::size_t bar;
    std::array<double, 3> closes;
};
using Wants = std::vector<Want>;

// The days end with the bars 8, 16, 20, 28, 36 | 44, 52, 60, 64 | 72, 80, 88, 92, 100 | 108.
// A stroke is a weekend. The bars 93 to 100 are 1 February, so January ends with 92.
// Ending at 09:00, a short day shows with its own last bar.
const Wants with_last_bar{{20, {20, 0, 0}}, {36, {36, 36, 0}}, {64, {64, 64, 0}},
                          {92, {92, 64, 92}}, {100, {100, 100, 92}}};
// Ending at the usual close, it shows with the first bar of the next trading day: 16 + 4 = 20
// with bar 21, 60 + 4 = 64 with bar 65, and 88 + 4 = 92 with bar 93.
const Wants with_next_day{{20, {16, 0, 0}}, {21, {20, 0, 0}}, {36, {36, 36, 0}},
                          {64, {60, 36, 0}}, {65, {64, 64, 0}}, {92, {88, 64, 0}},
                          {93, {92, 64, 92}}, {100, {100, 100, 92}}};
// With lookahead the first bar of a short day has the final closes.
const Wants with_first_bar{{17, {20, 36, 92}}, {61, {64, 64, 92}}, {89, {92, 100, 92}}};

enum class List { None, Holiday, ShortDays };
enum class Extra { None, Lookahead, OtherSymbol, Live };

bool ran(Reader& host, const char* name, const char* hours, bool ok, std::size_t bars) {
    if (ok && host.last_run_status() == 0 && host.last_error().empty() && host.reads.size() == bars)
        return true;
    std::cerr << "NOT COMPARED " << name << " [" << hours << "]: expected " << bars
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
    host.lookahead = extra == Extra::Lookahead;
    host.other_symbol = extra == Extra::OtherSymbol;
    set_symbol(host, hours.text, kind);
    bool ok = list == List::None || host.add_session_holiday(20300121);
    if (list == List::ShortDays)
        for (const int date : {20300116, 20300125, 20300131})
            ok = ok && host.add_session_correction(date, "0800-0900");
    // The list of the other symbol names the holiday alone.
    if (host.other_symbol)
        ok = ok && host.set_symbol_facts("B", "timezone", "UTC")
            && host.set_symbol_facts("B", "trading_hours", hours.text)
            && host.set_symbol_facts("B", "session_holidays", "20300121")
            && host.set_symbol_feed("B", "D", feed.days.data(), feed.closes.data(),
                                    static_cast<int>(feed.days.size()));
    if (ok && extra == Extra::Live) {
        // The bars up to the 30th at once, the others live as one trade each: a live run
        // takes no finished bar after a gap inside the usual hours.
        constexpr std::size_t known = 88;
        ok = host.stream_begin(chart.data(), static_cast<int>(known), "15", "15");
        for (std::size_t i = known; ok && i < chart.size(); ++i)
            ok = host.stream_push_tick({chart[i].timestamp, i, chart[i].close, 1})
                && host.stream_advance_time(chart[i].timestamp + quarter);
        ok = ok && host.stream_end(false);
    } else if (ok) {
        host.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    }
    if (!ran(host, name, hours.text, ok, chart.size())) return false;

    const char* const periods[]{"day", "week", "month"};
    const auto compare = [&](const char* who, const Wants& rows, std::size_t first, std::size_t count) {
        for (const auto& want : rows) {
            const auto& got = host.reads.at(chart[want.bar - 1].timestamp);
            for (std::size_t i = 0; i < count; ++i) {
                if (got[first + i] == want.closes[i]) continue;
                std::cerr << "FAIL " << name << " [" << hours.text << "; " << kind << "]: " << who
                          << periods[i] << " on bar " << want.bar << ": expected " << want.closes[i]
                          << ", got " << got[first + i] << '\n';
                ok = false;
            }
        }
    };
    compare("", wants, 0, 3);
    if (host.lookahead) compare("lookahead, ", with_first_bar, 3, 3);
    if (host.other_symbol) compare("the other symbol, ", with_next_day, 3, 1);
    return ok;
}

// The close of the week that each bar of a chart with few bars reads. The price counts them.
bool weeks(const char* name, const char* tf, const char* hours, int holiday,
           const std::vector<Stamp>& opens, const std::vector<double>& want) {
    std::vector<Bar> chart;
    for (const Stamp open : opens) {
        const double price = static_cast<double>(chart.size() + 1);
        chart.push_back({price, price, price, price, 1, open});
    }
    Reader host;
    host.periods = {"W"};
    set_symbol(host, hours, "futures");
    bool ok = host.add_session_holiday(holiday);
    if (ok) host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!ran(host, name, hours, ok, chart.size())) return false;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const double got = host.reads.at(chart[i].timestamp)[0];
        if (got == want.at(i)) continue;
        std::cerr << "FAIL " << name << " [" << hours << "]: week on bar " << i + 1 << ": expected "
                  << want[i] << ", got " << got << '\n';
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
        // The rule at the top; its first row is recorded on a chart.
        ok &= check(hours, "short days that the list does not name", "stock", List::Holiday, with_next_day);
        ok &= check(hours, "short days that the list names", "stock", List::ShortDays, with_last_bar);
        // As before: only the data tell, and a quote stream waits for the usual close.
        ok &= check(hours, "no list", "stock", List::None, with_last_bar);
        ok &= check(hours, "no list", "crypto", List::None, with_next_day);
        ok &= check(hours, "beside lookahead", "stock", List::Holiday, with_next_day, Extra::Lookahead);
        ok &= check(hours, "beside another symbol", "stock", List::ShortDays, with_last_bar, Extra::OtherSymbol);
        ok &= check(hours, "live", "stock", List::Holiday, with_next_day, Extra::Live);
    }
    // Daily bars. The 17th is a holiday with trading, which opens the 18th on the evening of
    // the 16th: that bar ends its week all the same. The 25th has no bar and is in no list,
    // so its week ends at its usual close and shows with the next bar.
    ok &= weeks("a daily chart", "1D", "1800-1700:23456", 20300117,
                {at(13, 1800), at(14, 1800), at(15, 1800), at(16, 1800), at(20, 1800),
                 at(21, 1800), at(22, 1800), at(23, 1800), at(27, 1800)},
                {0, 0, 0, 4, 4, 4, 4, 4, 8});
    // Friday, the 18th, is off instead. Its trading opens Monday's bar on the evening of the
    // 17th, and that bar opens the next week. So the week before ends with Thursday's bar, and
    // the new one goes on after Monday's, also when the chart stops there.
    const std::vector<Stamp> friday_off{
        at(13, 1800), at(14, 1800), at(15, 1800), at(16, 1800), at(17, 1800),
        at(21, 1800), at(22, 1800), at(23, 1800), at(24, 1800), at(27, 1800)};
    ok &= weeks("a daily chart with a Friday off", "1D", "1800-1700:23456", 20300118, friday_off,
                {0, 0, 0, 4, 4, 4, 4, 4, 9, 9});
    ok &= weeks("a daily chart that stops on that Monday", "1D", "1800-1700:23456", 20300118,
                {friday_off.begin(), friday_off.begin() + 5}, {0, 0, 0, 4, 4});
    // As before: a day that begins at night ends with its last whole slot, 13:30 to 13:45.
    ok &= weeks("hours that begin at night", "15", "1500-0500,0845-1350:23456", 20300201,
                {at(16, 1500), at(17, 1315), at(17, 1330), at(17, 1500), at(18, 1315),
                 at(18, 1330), at(18, 1500), at(21, 1330)},
                {0, 0, 0, 0, 0, 6, 6, 6});
    return ok ? 0 : 1;
}
