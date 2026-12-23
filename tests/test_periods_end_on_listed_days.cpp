#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// A day, several days, a week and a month end with their last trading day, at the close that
// the run's lists give that day. A run can list days in two ways: hours and holidays by date,
// or all of its trading days. Both answer alike. The list of all days says nothing about a
// date after its last one: there the usual hours hold. The hours, the dates and the prices
// are made up.

namespace {
using namespace pineforge;

constexpr std::array<const char*, 4> periods{"D", "2D", "W", "M"};
constexpr std::int64_t minute = 60'000, step = 20 * minute;
constexpr int usual = 120, early = 60;  // minutes of a session that opens at 08:00

struct Session {
    int month, day, length;
    std::int64_t open() const {
        return (native_calendar::native_civil_days(2031, month, day) * 1440 + 480) * minute;
    }
};

struct Requests final : source::PineStrategyHost {
    std::array<double, 2 * periods.size()> closes{};
    std::vector<std::array<double, 2 * periods.size()>> reads;

    void add(std::size_t from) {
        for (std::size_t i = 0; i < periods.size(); ++i)
            register_security_eval(static_cast<int>(from + i), periods[i], input_tf_, false, false);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        add(0);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (complete) closes[static_cast<std::size_t>(site)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        // The same requests once more, now made during the run.
        if (reads.empty()) add(periods.size());
        reads.push_back(closes);
    }
};

// Whether a period ends on the short day's last bar (E), on the first bar of the next
// session (N), or doesn't end with that day at all (-). One letter for each period.
struct Row {
    const char* name;
    std::vector<Session> all;                                 // the list of all trading days
    std::vector<std::pair<std::int32_t, const char*>> hours;  // hours of single dates
    std::vector<std::int32_t> holidays;
    const char* ends;
};

// `fed`: the run gets the symbol's daily bars, too. They date the days that traded, but
// the lists still say when each of them ends.
bool check(const std::vector<Session>& traded, const Row& row, const char* type, const char* ends,
           bool fed = false) {
    std::vector<Bar> chart, daily;
    std::size_t last = 0;
    for (const Session& session : traded) {
        const double first = 501 + static_cast<double>(chart.size());
        for (std::int64_t t = 0; t < session.length * minute; t += step) {
            const double price = 501 + static_cast<double>(chart.size());
            chart.push_back({price, price, price, price, 1, session.open() + t});
        }
        const double end = chart.back().close;
        daily.push_back({first, end, first, end, end - first + 1, session.open()});
        if (session.length == early) last = chart.size() - 1;
    }
    Requests host;
    host.set_syminfo_string("tickerid", "paper:anvil");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("0800-1000:23456");
    host.set_syminfo_type(type);
    SessionDates dates;
    for (const Session& session : row.all)
        dates.emplace_back(session.open(), session.open() + session.length * minute);
    bool set = row.all.empty() || host.set_symbol_calendar(dates);
    for (const auto& [date, hours] : row.hours) set = set && host.add_session_correction(date, hours);
    for (const auto date : row.holidays) set = set && host.add_session_holiday(date);
    if (fed) set = set && host.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size()));
    if (set) host.run(chart.data(), static_cast<int>(chart.size()), "20", "20");
    if (!set || !host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s, '%s': expected the lists, %zu bars and no error, got %zu and '%s'\n",
                     row.name, type, chart.size(), host.reads.size(), host.last_error().c_str());
        return false;
    }
    bool same = true;
    for (std::size_t i = 0; i < host.closes.size(); ++i) {
        const char end = ends[i % periods.size()];
        if (end == '-') continue;
        std::size_t shown = 0;
        while (shown < chart.size() && host.reads[shown][i] != chart[last].close) ++shown;
        const auto expected = end == 'E' ? last : last + 1;
        if (shown == expected) continue;
        std::fprintf(stderr, "FAIL %s%s, '%s', %s%s: expected close %g first on bar %zu, got it on bar %zu of %zu\n",
                     row.name, fed ? ", with daily bars" : "", type, periods[i % periods.size()],
                     i < periods.size() ? "" : " made during the run",
                     chart[last].close, expected, shown, chart.size());
        same = false;
    }
    return same;
}
}  // namespace

int main() {
    // The last trading day of a pair, a week and a month: Friday, 30 May. It stops an hour early.
    // The chart begins with that month, on Thursday, 1 May: one that began before the data
    // wouldn't be shown at all.
    std::vector<Session> month_end;
    for (int day = 1; day <= 30; ++day)
        if (day % 7 != 3 && day % 7 != 4) month_end.push_back({5, day, day == 30 ? early : usual});
    const auto until_friday = month_end;
    const std::vector<Session> until_thursday(month_end.begin(), month_end.end() - 1);
    month_end.push_back({6, 2, usual});
    month_end.push_back({6, 3, usual});
    auto friday_as_usual = until_friday;
    friday_as_usual.back().length = usual;
    const std::vector<Row> friday{
        {"hours of its own for the Friday", {}, {{20310530, "0800-0900"}}, {}, "EEEE"},
        {"all days, the short Friday last", until_friday, {}, {}, "EEEE"},
        {"all days with the next week", month_end, {}, {}, "EEEE"},
        {"all days until Thursday", until_thursday, {}, {}, "NNNN"},
        {"all days, the Friday as long as usual", friday_as_usual, {}, {}, "NNNN"},
        {"a holiday in another month", {}, {}, {20310901}, "NNNN"},
    };
    // A holiday cuts the week: Friday, 4 July. Thursday is the last day of a pair and stops early.
    const std::vector<Session> cut_week{{6, 30, usual}, {7, 1, usual}, {7, 2, usual}, {7, 3, early},
                                        {7, 7, usual}, {7, 8, usual}};
    const std::vector<Session> until_holiday(cut_week.begin(), cut_week.begin() + 4);
    const std::vector<Row> thursday{
        {"hours of its own for the Thursday and a holiday", {}, {{20310703, "0800-0900"}}, {20310704}, "EEE-"},
        {"all days, the short Thursday last, and a holiday", until_holiday, {}, {20310704}, "EEE-"},
        {"all days with the next week and a holiday", cut_week, {}, {20310704}, "EEE-"},
        {"all days with the next week, no Friday among them", cut_week, {}, {}, "EEE-"},
        // Nothing says that the Friday is off, so the week goes on until its usual end.
        {"all days, the short Thursday last", until_holiday, {}, {}, "EEN-"},
    };
    bool ok = true;
    for (const char* type : {"stock", "cfd"}) {
        for (const bool fed : {false, true}) {
            for (const Row& row : friday) ok &= check(month_end, row, type, row.ends, fed);
            for (const Row& row : thursday) ok &= check(cut_week, row, type, row.ends, fed);
        }
    }
    // Without a list the type decides whether a day ends with its last bar.
    const Row none{"no list", {}, {}, {}, ""};
    ok &= check(month_end, none, "stock", "EEEE");
    ok &= check(month_end, none, "cfd", "NNNN");
    return ok ? 0 : 1;
}
