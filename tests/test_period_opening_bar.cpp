// A requested day, week or month gives its value on the chart bar that reaches the
// period's end: by the usual hours, the holidays and the early closes. The bar that
// opens a period is asked like every later one. Where a closure that no list names
// ends a period, the first bar of the next one gives its value. A run without a list
// goes by its hours. timeframe.change() is true on each bar that opens a period but
// the chart's first. The dates are real, the prices are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day = 1440 * minute;

struct Market {
    const char* zone;
    const char* hours;
    const char* type;
    int open, close, early_close;  // UTC on the dates used here, 1330 for 13:30.
    bool overnight;                // Whether a day closes on the date of the next one.
};
constexpr Market summer{"America/New_York", "0930-1600", "stock", 1330, 2000, 1700, false};
constexpr Market winter{"America/New_York", "0930-1600", "stock", 1430, 2100, 1800, false};
constexpr Market night{"Asia/Taipei", "1500-0500,0845-1345", "futures", 700, 545, 2100, true};
// An early close of the market in New York, as its local hours.
constexpr char early_hours[] = "0930-1300";

// How the run knows the days off and the early closes.
enum class List { None, Dates, Sessions };

// A chart and the period that it requests. `dates` names the trading days, each with
// a mark for every bar of it: 'o' reads the bar's own period, '.' the one before. A '-'
// behind the date is an early close, a '|' begins a period. A date without a mark
// trades by the lists and has no bar.
struct Row {
    const char* name;
    const char* period;
    int width;  // Minutes of a chart bar.
    const Market& market;
    int year;
    const char* dates;
    std::vector<List> lists;
};

struct Date {
    Stamp number;  // Days since 1970-01-01.
    bool opens, early;
    std::string marks;
};

Stamp utc(Stamp date, int clock) { return date * day + (clock / 100 * 60 + clock % 100) * minute; }

std::vector<Date> dates_of(const Row& row) {
    std::vector<Date> dates;
    std::istringstream words(row.dates);
    bool opens = true;
    for (std::string word; words >> word;) {
        if (word == "|") {
            opens = true;
            continue;
        }
        const int date = std::stoi(word.substr(0, 4));
        const bool early = word.size() > 4 && word[4] == '-';
        dates.push_back({native_calendar::native_civil_days(row.year, date / 100, date % 100), opens, early,
                         word.substr(early ? 5 : 4)});
        opens = false;
    }
    return dates;
}

// What one chart bar reads, 0 for no value: a request that the run knows from its start,
// one whose timeframe is chosen while it runs, and the same with gaps.
struct Read {
    double known = 0, chosen = 0, with_gaps = 0;
    bool change = false;
};

struct Chart {
    std::vector<Bar> bars;
    std::vector<Read> reads;
};

// The price counts the bars.
Chart chart_of(const Row& row, const std::vector<Date>& dates) {
    Chart chart;
    double before = 0;  // The last price of the period before.
    bool given = true;  // Whether a bar of the period has read its value.
    for (const auto& date : dates) {
        for (std::size_t i = 0; i < date.marks.size(); ++i) {
            const double last = static_cast<double>(chart.bars.size()), price = last + 1;
            const bool opens = i == 0 && date.opens, own = date.marks[i] == 'o';
            double late = 0;
            if (opens) {
                before = last;
                if (!given) late = last;
                given = false;
            }
            given = given || own;
            chart.bars.push_back({price, price, price, price, 1,
                                  utc(date.number, row.market.open) + static_cast<Stamp>(i) * row.width * minute});
            const double value = own ? price : before;
            chart.reads.push_back({value, value, own ? price : late, opens && last > 0});
        }
    }
    return chart;
}

struct Reader final : source::PineStrategyHost {
    std::string period;
    std::vector<Read> reads;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, period, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_.known = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto at = static_cast<std::uint64_t>(reads.size());
        const auto ask = [&](auto& cursor, bool gaps, double& value) {
            if (!cursor) cursor.emplace(make_runtime_security_cursor(period, false, gaps, false));
            if (gaps) value = 0;
            cursor->feed({bar, at, at + 1}, [&](const Bar& requested, bool complete) {
                if (complete) value = requested.close;
            }, [] {});
        };
        ask(chosen_, false, now_.chosen);
        ask(with_gaps_, true, now_.with_gaps);
        now_.change = at > 0 && tf_change(previous_, bar.timestamp, period, syminfo_.timezone, syminfo_.session);
        reads.push_back(now_);
        previous_ = bar.timestamp;
    }

private:
    Read now_;
    std::optional<source::PineRuntimeSecurityCursor> chosen_, with_gaps_;
    Stamp previous_ = 0;
};

bool set_up(Reader& reader, const Row& row, const std::vector<Date>& dates, List list) {
    const auto& market = row.market;
    reader.period = row.period;
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    reader.set_syminfo_type(market.type);
    // A period that began before the chart's first bar is read, too.
    reader.set_syminfo_metadata("security_range_start_ms",
        static_cast<double>(utc(native_calendar::native_civil_days(row.year, 1, 1), 0)));
    bool ready = reader.set_syminfo_string("tickerid", "TEST:PERIODS");
    if (list == List::Sessions) {
        std::vector<std::pair<Stamp, Stamp>> sessions;
        const std::size_t to_close = market.overnight ? 1 : 0;
        for (std::size_t i = 0; i + to_close < dates.size(); ++i)
            sessions.emplace_back(utc(dates[i].number, market.open),
                dates[i].early ? utc(dates[i].number, market.early_close)
                               : utc(dates[i + to_close].number, market.close));
        return ready && reader.set_symbol_calendar(sessions);
    }
    if (list == List::None) return ready;
    // Every weekday that the row doesn't name is a day off.
    std::size_t next = 0;
    for (Stamp date = dates.front().number; date <= dates.back().number; ++date) {
        const auto civil = native_calendar::native_civil_date(date);
        const int key = static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
        if (dates[next].number == date) {
            if (dates[next].early) ready = ready && reader.add_session_correction(key, early_hours);
            ++next;
        } else if ((date + 3) % 7 < 5) {
            ready = ready && reader.add_session_holiday(key);
        }
    }
    return ready;
}

bool check(const Row& row, List list) {
    const auto dates = dates_of(row);
    const auto chart = chart_of(row, dates);
    const auto name = std::string(row.name) + (list == List::None ? ", no list"
        : list == List::Dates ? ", a list of dates" : ", a list of sessions");
    const auto timeframe = row.width == 1440 ? std::string("1D") : std::to_string(row.width);
    Reader reader;
    const bool ready = set_up(reader, row, dates, list);
    if (ready) reader.run(chart.bars.data(), static_cast<int>(chart.bars.size()), timeframe, timeframe);
    if (!ready || reader.last_run_status() || !reader.last_error().empty()
        || reader.reads.size() != chart.bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected setup 1, status 0, no error and " << chart.bars.size()
                  << " bars; got " << ready << ", " << reader.last_run_status() << ", '" << reader.last_error()
                  << "' and " << reader.reads.size() << '\n';
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < chart.bars.size(); ++i) {
        const auto compare = [&](const char* what, double want, double got) {
            if (want == got) return;
            std::cerr << "FAIL " << name << ": " << what << " on bar " << i + 1 << " of " << chart.bars.size()
                      << ": expected " << want << ", got " << got << '\n';
            ok = false;
        };
        const auto &want = chart.reads[i], &got = reader.reads[i];
        compare("request", want.known, got.known);
        compare("request chosen at run time", want.chosen, got.chosen);
        // With gaps it isn't told the next bar. A list of sessions then ends a day with
        // its last whole bar, so two bars of 240 minutes are not compared there.
        if (list != List::Sessions || row.width != 240)
            compare("request chosen at run time, with gaps", want.with_gaps, got.with_gaps);
        compare("timeframe.change", want.change, got.change);
    }
    return ok;
}
}  // namespace

int main() {
    const Row rows[] = {
        // Labor Day is a holiday. From 11 to 14 September the market stayed closed.
        {"a closure that no list names", "W", 1440, summer, 2001,
         "0827. 0828. 0829. 0830. 0831o | 0904. 0905. 0906. 0907o | 0910. 0911 0912 0913 0914 | "
         "0917. 0918. 0919. 0920. 0921o | 0924",
         {List::Dates, List::Sessions}},
        {"the same closure in the list", "W", 1440, summer, 2001,
         "0904. 0905. 0906. 0907o | 0910o | 0917. 0918. 0919. 0920. 0921o | 0924",
         {List::Dates, List::Sessions}},
        // The weeks before and after the New Year holiday have two days each. A bar opens
        // on the date before the one it trades for, 1 February for Friday the 2nd.
        {"short weeks of a night market", "W", 1440, night, 2024,
         "0126. 0129. 0130. 0131. 0201o | 0202. 0205-o | 0214. 0215o | 0216. 0219. 0220. 0221. 0222o | "
         "0223. 0226. 0227. 0229o | 0301 0304",
         {List::Sessions}},
        {"a half day after a holiday", "D", 240, winter, 2025,
         "1125.o | 1126.o | 1128-o | 1201.o | 1202.o | 1203", {List::Dates, List::Sessions}},
        {"a half day before a holiday", "D", 240, winter, 2025,
         "1222.o | 1223.o | 1224-o | 1226.o | 1229.o | 1230", {List::Dates, List::Sessions}},
        {"one bar a day", "D", 390, winter, 2025,
         "1201o | 1202o | 1203o | 1204o | 1205o | 1208o | 1209o | 1210o | 1211o | 1212o | 1215o | 1216o | "
         "1217o | 1218o | 1219o | 1222o | 1223o | 1224-o | 1226o | 1229o | 1230o | 1231",
         {List::None, List::Dates, List::Sessions}},
        {"a month of one trading day", "M", 1440, summer, 2001,
         "0829. 0830. 0831o | 0904o | 1001", {List::Dates, List::Sessions}},
        {"a chart that begins on a Friday", "W", 1440, summer, 2001,
         "0608o | 0611. 0612. 0613. 0614. 0615o | 0618.", {List::None}},
    };
    bool ok = true;
    for (const auto& row : rows)
        for (const auto list : row.lists) ok &= check(row, list);
    return ok ? 0 : 1;
}
