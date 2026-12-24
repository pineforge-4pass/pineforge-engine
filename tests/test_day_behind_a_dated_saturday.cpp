#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// With hours such as 1500-0500,0845-1345 a trading day opens with the night on the trading date before
// its own (docs/pages/timeframes.md). A Saturday with hours of its own is such a date: Friday's evening
// is its night, and Monday's day opens on the Saturday's evening. On a chart of daily bars time("D")
// shows that, and timeframe.change("D") is true on both bars. The pairs of "2D" count the Saturday. On
// each of its bars a pair shows the opening of its first date and the close of its second one, and
// inside the requested pair time_close and time_tradingday are those of the second one, too. A requested
// week that ends with the Saturday comes with the Saturday's bar and holds it. So do two weeks, and with
// lookahead the next ones begin on the bar behind it, with that one's opening and price. With the Monday off
// the Saturday's evening is Tuesday's, if Tuesday's bar shows it. One stamped at midnight doesn't, and Tuesday
// opens on Monday's evening then. Hours of its own for a date that trades anyway move no opening. The prices are
// made up: a bar trades at its number.
//
// The rows of the Saturday's evening can be missing. A chart that joins its days from shorter bars has Monday
// with its day part alone then, and dates it by its rows. The pair of the Saturday and that Monday still ends
// with Monday's close, on both of its bars.
//
// The Tuesday behind a Monday off can end its month. Its bar opens with the night in front of the day off, more
// than two days ahead of its close. "With lookahead off, a chart bar sees the last period that has ended by the
// chart bar's end" (docs/pages/mtf.md), so the month comes with that bar and not with the next one.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(Stamp year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
// The clock of the market is eight hours ahead of UTC.
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }

// The 1st of January is a Tuesday. The bars before the first date read only lead up to it.
// The first date read is the year's first Monday, from which two weeks are counted on.
constexpr Stamp first_date = on(2029, 12, 17), new_year = on(2030, 1, 1), first_read = on(2030, 1, 7);
constexpr Stamp last_date = on(2030, 2, 8);

struct Market {
    const char* night;
    const char* day;
    const char* short_day;              // the day part of a date that ends early
    const char* named;                  // the days that the hours name, or none
    int evening, closes, short_closes;  // in minutes from midnight
    int night_ends, opens;              // the same, of the night and of the day part
};
constexpr Market markets[]{
    {"1500-0500", "0845-1345", "0845-1200", ":23456", 900, 825, 720, 1740, 525},
    {"1500-0500", "0845-1345", "0845-1200", "", 900, 825, 720, 1740, 525},
    {"1700-0100", "0900-1500", "0900-1300", ":23456", 1020, 900, 780, 1500, 540},
};

struct Case {
    const char* name;
    Stamp own;        // the date with hours of its own
    bool ends_early;  // whether these end before the usual ones
    Stamp off;        // a day off, or 0
};
constexpr Case cases[]{
    {"a Saturday that begins a pair", on(2030, 1, 19), false, 0},
    {"a Saturday that ends a pair", on(2030, 1, 12), false, 0},
    {"a Saturday with the Monday behind it off", on(2030, 1, 19), false, on(2030, 1, 21)},
    {"a Tuesday with hours of its own", on(2030, 1, 15), false, 0},
    {"a Friday that ends early", on(2030, 1, 18), true, 0},
};

struct Calendar {
    const Market& market;
    const Case& dates;

    bool trades(Stamp date) const {
        return date != dates.off && ((date + 3) % 7 < 5 || date == dates.own);  // from Monday to Friday
    }
    Stamp next(Stamp date) const {
        do ++date;
        while (!trades(date));
        return date;
    }
    Stamp before(Stamp date) const {
        do --date;
        while (!trades(date));
        return date;
    }
    Stamp opening(Stamp date) const { return local(before(date), market.evening); }
    Stamp closing(Stamp date) const {
        return local(date, date == dates.own && dates.ends_early ? market.short_closes : market.closes);
    }
    // Whether a pair begins with `date`. They are counted from 1 January on.
    bool begins_pair(Stamp date) const {
        int earlier = 0;
        for (Stamp day = new_year; day < date; ++day) earlier += trades(day);
        return earlier % 2 == 0;
    }
    bool ends_week(Stamp date) const { return (next(date) + 3) / 7 != (date + 3) / 7; }
};

std::int32_t number(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<std::int32_t>(civil.year * 10000 + civil.month * 100 + civil.day);
}

constexpr const char* names[]{
    "time(\"D\")", "time_close(\"D\")", "timeframe.change(\"D\")", "time(\"2D\")", "time_close(\"2D\")",
    "the price of the last \"2D\"", "time_close inside it", "time_tradingday inside it",
    "the price of the last \"W\"", "time_close inside the last \"W\"", "time inside \"2W\" with lookahead",
    "the first price in it", "the last price in it"};

struct Reader final : source::PineStrategyHost {
    std::vector<std::vector<Stamp>> reads;  // by chart bar, in the order of the names

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "2D", input_tf_, false, false);
        register_security_eval(1, "W", input_tf_, false, false);
        register_security_eval(2, "2W", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 2)
            weeks_ = {bar.timestamp, static_cast<Stamp>(bar.open), static_cast<Stamp>(bar.close)};
        else if (complete)
            requested_[id] = {static_cast<Stamp>(bar.close), time_close(),
                              pine_time_tradingday_calendar(bar.timestamp)};
    }
    void on_source_bar(const Bar& bar) override {
        const Stamp at = bar.timestamp;
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session;
        const auto opens = [&](const char* timeframe) {
            return pine_time(at, timeframe, "", "", session_timeframe(), zone, hours);
        };
        const auto closes = [&](const char* timeframe) {
            return pine_time_close(at, timeframe, "", "", session_timeframe(), zone, hours);
        };
        const bool changes = !reads.empty() && tf_change(previous_, at, "D", zone, hours);
        const auto &pair = requested_[0], &week = requested_[1];
        reads.push_back({opens("D"), closes("D"), changes ? 1 : 0, opens("2D"), closes("2D"), pair.price,
                         pair.closes, pair.date, week.price, week.closes, weeks_.opens, weeks_.first, weeks_.last});
        previous_ = at;
    }

private:
    struct Requested {
        Stamp price = 0, closes = 0, date = 0;
    };
    struct Ahead {
        Stamp opens = 0, first = 0, last = 0;
    };
    Requested requested_[2];
    Ahead weeks_;
    Stamp previous_ = 0;
};

bool check(const Market& market, const Case& dates, bool any_day, bool at_midnight) {
    const Calendar calendar{market, dates};
    std::vector<Bar> rows;
    std::vector<Stamp> trading;
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!calendar.trades(date)) continue;
        const double price = static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, at_midnight ? local(date, 0) : calendar.opening(date)});
        trading.push_back(date);
    }
    const std::string night = std::string(market.night) + ',';
    const std::string own = night + (dates.ends_early ? market.short_day : market.day) + (any_day ? ":1234567" : "");
    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT-8");
    reader.set_syminfo_session(night + market.day + market.named);
    bool told = reader.add_session_correction(number(dates.own), own.c_str());
    if (dates.off) told = reader.add_session_holiday(number(dates.off)) && told;
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    const auto name = night + market.day + market.named + ", " + dates.name + ", " + own + ", rows stamped at "
        + (at_midnight ? "midnight" : "the opening");
    if (!told || reader.last_run_status() || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    const auto price = [&](Stamp date) {
        return static_cast<Stamp>(std::lower_bound(trading.begin(), trading.end(), date) - trading.begin());
    };
    // expectation corrected: the Saturday's evening -> the Monday's, because midnight doesn't show the night in front
    // of a day off (docs/pages/timeframes.md), as recorded on TradingView.
    const auto opening = [&](Stamp date) {
        return at_midnight && date - 1 == dates.off ? local(date - 1, market.evening) : calendar.opening(date);
    };
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Stamp date = trading[i];
        if (date < first_read) continue;
        const bool begins = calendar.begins_pair(date);
        const Stamp first = begins ? date : calendar.before(date), second = begins ? calendar.next(date) : date;
        const Stamp pair = begins ? calendar.before(date) : date;  // the last date of the last whole pair
        Stamp week = date;                                         // and that of the last whole week
        while (!calendar.ends_week(week)) week = calendar.before(week);
        // The two weeks that hold the date. The last ones go on behind the file.
        const Stamp behind = date - (date - first_read) % 14 + 14, begun = calendar.next(behind - 15);
        const Stamp wanted[]{opening(date),            calendar.closing(date), 1,
                             opening(first),           calendar.closing(second), price(pair),
                             calendar.closing(pair),   pair * 1440 * minute,     price(week),
                             calendar.closing(week),   opening(begun),           price(begun),
                             price(std::min(calendar.before(behind), last_date))};
        static_assert(std::size(wanted) == std::size(names));
        for (std::size_t n = 0; n < std::size(names); ++n) {
            const Stamp got = reader.reads[i][n];
            if (got == wanted[n]) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << names[n] << " on the bar of " << number(date) << ": expected "
                      << wanted[n] << ", got " << got << '\n';
        }
    }
    return ok;
}

// The pairs on a chart of days that is joined from bars of 15 minutes. The Saturday's evening has none.
bool check_joined(const Market& market, bool any_day) {
    const Case& dates = cases[0];
    const Calendar calendar{market, dates};
    std::vector<Bar> rows;
    std::vector<Stamp> trading;
    for (Stamp date = on(2030, 1, 14); date <= on(2030, 1, 25); ++date) {
        if (!calendar.trades(date)) continue;
        const Stamp before = calendar.before(date);
        const auto trade = [&](Stamp day, int from, int until) {
            for (int at = from; at < until; at += 15) rows.push_back({1, 1, 1, 1, 1, local(day, at)});
        };
        if (before != dates.own) trade(before, market.evening, market.night_ends);
        trade(date, market.opens, market.closes);
        trading.push_back(date);
    }
    const std::string hours = std::string(market.night) + ',' + market.day;
    const std::string own = hours + (any_day ? ":1234567" : "");
    const std::string name = hours + market.named + ", days joined from shorter bars, " + own;
    Reader reader;
    reader.set_syminfo_timezone("Etc/GMT-8");
    reader.set_syminfo_session(hours + market.named);
    const bool told = reader.add_session_correction(number(dates.own), own.c_str());
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "15", "1D");
    if (!told || reader.last_run_status() || !reader.last_error().empty() || reader.reads.size() != trading.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << trading.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 1; i < trading.size(); ++i) {  // the first pair began before these bars
        const Stamp date = trading[i];
        const bool begins = calendar.begins_pair(date);
        const Stamp wanted[]{calendar.opening(begins ? date : calendar.before(date)),
                             calendar.closing(begins ? calendar.next(date) : date)};
        for (const std::size_t n : {3, 4}) {  // time("2D") and time_close("2D")
            const Stamp got = reader.reads[i][n], want = wanted[n - 3];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << names[n] << " on the bar of " << number(date) << ": expected "
                      << want << ", got " << got << '\n';
        }
    }
    return ok;
}

// The last price and the close of the last whole "M", and of the last whole "2M".
struct Months final : source::PineStrategyHost {
    std::vector<std::array<Stamp, 4>> reads;  // by chart bar

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "M", input_tf_, false, false);
        register_security_eval(1, "2M", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(2 * id);
        if (!complete) return;
        last_[place] = static_cast<Stamp>(bar.close);
        last_[place + 1] = time_close();
    }
    void on_source_bar(const Bar&) override { reads.push_back(last_); }

private:
    std::array<Stamp, 4> last_{};
};

// From 1 March on. April ends with Tuesday the 30th, and so do two months that are counted from January.
bool check_months(const Market& market, const Case& dates) {
    const Calendar calendar{market, dates};
    std::vector<Bar> rows;
    std::vector<Stamp> trading;
    for (Stamp date = on(2030, 3, 1); date <= on(2030, 5, 10); ++date) {
        if (!calendar.trades(date)) continue;
        trading.push_back(date);
        const double price = static_cast<double>(trading.size());
        rows.push_back({price, price, price, price, 1, calendar.opening(date)});
    }
    const std::string hours = std::string(market.night) + ',' + market.day;
    const std::string name = hours + market.named + ", the month's last day behind " + dates.name;
    Months reader;
    reader.set_syminfo_type("futures");
    reader.set_syminfo_timezone("Etc/GMT-8");
    reader.set_syminfo_session(hours + market.named);
    bool told = reader.add_session_holiday(number(dates.off));
    if (dates.own) told = reader.add_session_correction(number(dates.own), hours.c_str()) && told;
    if (told) reader.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!told || reader.last_run_status() || !reader.last_error().empty() || reader.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " bars without an error, got "
                  << reader.reads.size() << " and '" << reader.last_error() << "'\n";
        return false;
    }
    const auto month = [](Stamp date) { return native_calendar::native_civil_date(date).month; };
    constexpr const char* what[]{"the price of the last \"M\"", "time_close inside it",
                                 "the price of the last \"2M\"", "time_close inside it"};
    bool ok = true;
    std::array<Stamp, 4> want{};
    for (std::size_t i = 0; i < trading.size(); ++i) {
        const Stamp date = trading[i], price = static_cast<Stamp>(i) + 1;
        if (month(calendar.next(date)) != month(date)) {
            want[0] = price;
            want[1] = calendar.closing(date);
            if (month(date) % 2 == 0) {
                want[2] = want[0];
                want[3] = want[1];
            }
        }
        for (std::size_t n = 0; n < want.size(); ++n) {
            if (reader.reads[i][n] == want[n]) continue;
            ok = false;
            std::cerr << "FAIL [" << name << "] " << what[n] << " on the bar of " << number(date) << ": expected "
                      << want[n] << ", got " << reader.reads[i][n] << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const Case& dates : cases)
            for (const bool any_day : {false, true}) {
                ok &= check(market, dates, any_day, false);
                // Hours that name no days can open on Sunday's evening, too, and Monday's midnight lies in it.
                if (*market.named) ok &= check(market, dates, any_day, true);
            }
        for (const bool any_day : {false, true}) ok &= check_joined(market, any_day);
        constexpr Stamp monday_off = on(2030, 4, 29);
        ok &= check_months(market, {"a Saturday and a Monday off", monday_off - 2, false, monday_off});
        ok &= check_months(market, {"a Monday off", 0, false, monday_off});
    }
    return ok ? 0 : 1;
}
