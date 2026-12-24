#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A coin trades around the clock. A future on an index opens on Sunday's evening, at 17:00 in Chicago, 23:00 UTC in
// winter. The exchange's file of that future can be cut at a midnight, that of UTC or of another place. Then the day,
// the week and the month that begin with a Sunday are stamped many hours ahead of their first price. With lookahead a
// chart sees "the last bar of the other symbol ... that opened by the chart bar's open" (docs/pages/mtf.md), and "no
// script sees a price before its chart has it" (the same page). So such a bar shows from the opening of its market on.
//
// Another future trades at night and by day, in Taiwan from 15:00 to 05:00 and from 08:45 to 13:45. Midnight in UTC
// lies in the pause between the two. A day that is cut there opens at 08:45 and ends with the next night. The night of
// a Monday lies on Friday's evening (docs/pages/timeframes.md). So behind a weekend this market opens on Monday at
// 08:45, also where its own midnight cuts the file. A grain has its night on Sunday's evening. There the end of the bar
// in front tells which of the two evenings trades. Behind a Wednesday off the night in front of Thursday has traded on
// Tuesday, or not at all. So Thursday's bar that is cut at midnight in UTC, 08:00 there, opens at 08:45, too.
//
// A grain's day that has its date in UTC is stamped on the evening before, an hour ahead of its night. It ends with its
// own date, so nothing cuts such a file, and Monday's bar shows from Sunday's evening on. That goes for hours that name
// their days as well, although these put the night of a Monday on Friday's evening.
//
// Any other stamp is the bar's own, and the bar shows from there on. That can be its opening, also behind a Saturday
// that trades. It can be a date alone, of a day that has opened on the evening before (docs/pages/mtf.md). And it can
// be its close: "one with lookahead on" reads "the last bar that opened by its open" (strategy_set_symbol_feed), and
// the stamp is what the file has for the opening. Such a bar must not wait for the next session as well.
//
// But the ends on file can show that such dates stand for whole days: "Days that end ahead of the next opening are
// whole ones, and each then opens with the trading of its date" (docs/pages/mtf.md), and so do the week and the month
// that begin with one. With a night apart from the day "a Monday shows from Sunday's evening on, and the day behind a
// day off from its stamp on" (the same page). Where a Saturday trades without a word to the run, the Friday's evening
// is in its bar and not in Monday's. By the hours that isn't so, and there every date waits for its stamp.
//
// In Taiwan the evening in front of a day off trades, and the next one doesn't. The file can have a bar with the date
// of the day off that holds this evening alone. "If the bar in front ends with a night, the date of that night was off
// by day. Then the next day opens by day: at 08:45" (the same page), and so does a week that begins with it.
//
// A Monday can be off without a word to the run, and with it the first weekday of a month. "If the days of the other
// symbol are on file beside its weeks, months or bars of several days, each of these opens with the first of its days
// there" (docs/pages/mtf.md). Without the days nothing tells it, and such a bar opens by the usual hours.
//
// The day off can also lie inside a bar, as Christmas does where the index is cut at midnight UTC: the bar is stamped
// 23 hours ahead of its first trade. "Where the market trades across the cut, each bar begins at the end of the one in
// front. If one does not, its session has not traded up to there, and the bar opens with the next session" (the same
// page). A symbol that trades too thinly can look like that, too, when the first hour of a session brings no trade.
// That bar comes with the next session as well: "late then, never early".
//
// The chart can be one of days, too, of a currency pair that opens at 17:00 in New York, 22:00 UTC. On most days it has
// opened ahead of the index at 23:00 and of Tokyo at 0:00, and doesn't show what these open with. But if the pair was
// shut on that Monday as well, the stamp of its next bar "doesn't tell then at which hour it had its first price. So it
// already shows a bar that waits for the end of a day off, if that one opens inside it" (docs/pages/mtf.md). Nothing
// tells that of the first bar of the chart, either.
//
// Without lookahead the end of a bar counts alone, as it is handed in. A file without ends lets each bar last as long
// as its timeframe. But days "end with the hours that you give", "if they are stamped at the opening" (CHANGELOG.md).
//
// The dates and the prices are made up: each row of a quarter of an hour trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, quarter = 15 * minute, hour = 60 * minute, whole_day = 24 * hour;
// Days are counted from 1 January 1970. This one is Monday, 2 December 2024. The Sunday before it begins the month.
constexpr int monday = 20'059, december = monday - 1, november = december - 30;
constexpr int first_date = monday - 28, last_date = monday + 11;  // of the other markets
constexpr int first_day = monday - 14, last_day = monday + 13;    // of the coin's chart
constexpr bool weekday(int day) { return (day + 3) % 7 < 5; }
constexpr int weekday_before(int day) {
    do --day;
    while (!weekday(day));
    return day;
}

constexpr const char* units[]{"1D", "1W", "1M"};
constexpr Stamp lengths[]{whole_day, 7 * whole_day, 28 * whole_day};
constexpr std::size_t asked = std::size(units);
constexpr const char* ways[]{"with lookahead", "without lookahead", "with lookahead, requested during the run"};
constexpr std::size_t requests = std::size(ways) * asked;

struct Market {
    const char *name, *zone, *hours;
    // In minutes from the date's midnight in UTC. Without a night both of its times are 0.
    int night_opens, night_closes, opens, closes;
    bool night_before = false;  // on the trading date before, not on this one
    int saturday = 0;           // one that trades, too
    int off = 0, off_again = 0;  // weekdays that don't trade
    int quiet = 0;               // a date without a trade in its first hour
    bool no_night = false;       // whether the date behind a weekday off trades without its night
    bool night_alone = false;    // whether that weekday off has its own night, and a bar for it
};
constexpr Market markets[]{
    {"a future on an index", "America/Chicago", "1700-1600", 0, 0, -60, 1320},
    {"a future with a night apart", "Asia/Taipei", "1500-0500,0845-1345", 420, 1260, 45, 345, true},
    {"a grain", "America/Chicago", "1900-0745,0830-1320", 60, 825, 870, 1160},
    {"a share", "America/New_York", "0930-1600", 0, 0, 870, 1260},
};
constexpr Market with_named_days{"a grain whose hours name its days", "America/Chicago", "1900-0745,0830-1320:23456",
                                 60, 825, 870, 1160};
constexpr Market with_a_saturday{"a future with a night apart, one Saturday included", "Asia/Taipei",
                                 "1500-0500,0845-1345", 420, 1260, 45, 345, true, monday - 9};
constexpr Market with_a_day_off[]{
    {"a share in Tokyo, a Monday off", "Asia/Tokyo", "0900-1530", 0, 0, 0, 390, false, 0, monday},
    {"a grain, a Monday off", "America/Chicago", "1900-0745,0830-1320", 60, 825, 870, 1160, false, 0, monday},
    {"a share in New York, a Monday off", "America/New_York", "0930-1600", 0, 0, 870, 1260, false, 0, monday},
};
constexpr Market taiwan_with_a_day_off[]{
    {"a future with a night apart, a Wednesday off", "Asia/Taipei", "1500-0500,0845-1345", 420, 1260, 45, 345, true, 0,
     monday + 2},
    {"a future with a night apart, a Wednesday off and no night behind it", "Asia/Taipei", "1500-0500,0845-1345", 420,
     1260, 45, 345, true, 0, monday + 2, 0, 0, true},
};
constexpr Market taiwan_behind_a_night[]{
    {"a future with a night apart, a Wednesday off behind its night", "Asia/Taipei", "1500-0500,0845-1345", 420, 1260,
     45, 345, true, 0, monday + 2, 0, 0, true, true},
    {"a future with a night apart, a Friday off behind its night", "Asia/Taipei", "1500-0500,0845-1345", 420, 1260, 45,
     345, true, 0, monday + 4, 0, 0, true, true},
};
// Two days off a week apart, as Christmas and New Year.
constexpr Market index_with_days_off{"a future on an index, two Mondays off", "America/Chicago", "1700-1600",
                                     0, 0, -60, 1320, false, 0, monday, monday + 7};
constexpr Market thin_index{"a future that trades thinly", "America/Chicago", "1700-1600",
                            0, 0, -60, 1320, false, 0, 0, 0, monday + 3};
constexpr Market index_with_a_day_off{"a future on an index, a Monday off", "America/Chicago", "1700-1600",
                                      0, 0, -60, 1320, false, 0, monday};
constexpr Market tokyo_with_two_days_off{"a share in Tokyo, a Monday and a Tuesday off", "Asia/Tokyo", "0900-1530",
                                         0, 0, 0, 390, false, 0, monday, monday + 1};
constexpr Market pair{"a currency pair", "America/New_York", "1700-1700", 0, 0, -120, 1320};
constexpr Market pair_with_a_day_off{"a currency pair, a Monday off", "America/New_York", "1700-1700",
                                     0, 0, -120, 1320, false, 0, monday};

struct Row {
    Bar bar;
    int date;    // for which it trades
    Stamp ends;  // the last one of a session with the close
};
std::vector<Row> rows_of(const Market& market) {
    std::vector<Row> rows;
    const auto trade = [&](int day, int from, int until, int date) {
        const Stamp close = day * whole_day + until * minute;
        for (Stamp time = day * whole_day + from * minute; time < close; time += quarter) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({{price, price, price, price, 1, time}, date, std::min(time + quarter, close)});
        }
    };
    int before = first_date - 3;
    for (int date = first_date; date <= last_date; ++date) {
        if (date == market.off && market.night_alone) trade(before, market.night_opens, market.night_closes, date);
        if ((!weekday(date) && date != market.saturday) || date == market.off || date == market.off_again) continue;
        const bool behind_day_off = before != weekday_before(date);
        if (!market.no_night || !behind_day_off)
            trade(market.night_before ? before : date, market.night_opens, market.night_closes, date);
        trade(date, market.opens + (date == market.quiet ? 60 : 0), market.closes, date);
        before = date;
    }
    return rows;
}

enum class Stamped { cut, date, calendar, opening, close };
struct File {
    const char* name;
    Stamped stamped;
    int cut = 0;  // so many hours behind midnight in UTC
    bool has_ends = true;
};
constexpr File cut_files[]{{"cut at midnight UTC", Stamped::cut, 0},
                           {"cut at 05:00 UTC", Stamped::cut, 5},
                           {"cut at 16:00 UTC", Stamped::cut, 16}};
constexpr File own_files[]{{"stamped with their dates", Stamped::date},
                           {"stamped with their dates, without ends", Stamped::date, 0, false},
                           {"stamped at their openings", Stamped::opening},
                           {"stamped at their closes, without ends", Stamped::close, 0, false}};
constexpr File chicago{"stamped with their dates at the midnights of Chicago", Stamped::date, 6};
constexpr File taiwan{"stamped with their dates at the midnights of Taiwan", Stamped::date, -8};
// Each week has the date of its Monday and each month that of its 1st, whether these trade or not.
constexpr File calendar_files[]{{"stamped by the calendar", Stamped::calendar},
                                {"stamped by the calendar, without ends", Stamped::calendar, 0, false}};
// Its midnights are the openings of the index.
constexpr File berlin{"stamped by the calendar of Berlin", Stamped::calendar, -1};

struct Period {
    Bar bar;
    Stamp begins;     // from here on a chart shows it with lookahead
    bool at_opening;  // whether it is stamped there
    Stamp end = 0;    // as handed in
    Stamp over = 0;   // from here on a chart shows it without lookahead
};
std::vector<Period> on_file(const std::vector<Row>& rows, const File& file, std::size_t unit) {
    const bool cut = file.stamped == Stamped::cut;
    std::vector<Period> periods;
    int held = 0;
    for (const Row& row : rows) {
        const auto& bar = row.bar;
        const int day = cut ? static_cast<int>((bar.timestamp - file.cut * hour) / whole_day) : row.date;
        // A week that is cut begins with the Sunday, and any other one with its Monday.
        const int first = unit == 0 ? day : unit == 2 ? (day < december ? november : december)
                        : cut ? day - (day + 4) % 7 : day - (day + 3) % 7;
        if (periods.empty() || first != held) {
            const Stamp stamp = cut || file.stamped == Stamped::calendar ? first * whole_day + file.cut * hour
                              : file.stamped == Stamped::date ? day * whole_day + file.cut * hour : bar.timestamp;
            periods.push_back({{bar.open, bar.high, bar.low, bar.close, 0, stamp}, std::max(stamp, bar.timestamp),
                               stamp == bar.timestamp && file.stamped != Stamped::close});
        }
        auto& period = periods.back();
        period.bar.high = period.bar.close = bar.close;
        period.bar.volume += bar.volume;
        // A night alone is over ahead of the date with which its bar is stamped. But no bar may end ahead of its stamp.
        period.end = period.over = std::max(period.bar.timestamp + 1, row.ends);
        if (file.stamped == Stamped::close) period.begins = period.bar.timestamp = period.over;
        held = first;
    }
    for (std::size_t i = 0; !file.has_ends && i < periods.size(); ++i) {
        auto& period = periods[i];
        period.end = period.bar.timestamp + lengths[unit];
        if (i + 1 < periods.size()) period.end = std::min(period.end, periods[i + 1].bar.timestamp);
        if (unit != 0 || !period.at_opening) period.over = period.end;
    }
    return periods;
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { shown = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Each request is known before the run, and one with lookahead is made again during it. Without a market of its own the
// chart is that of a coin.
struct Chart final : source::PineStrategyHost {
    const std::size_t from;  // the first of the units that it asks for
    std::array<double, requests> now{};
    std::vector<std::array<double, requests>> reads;

    Chart(const Market* own, std::size_t first_unit) : from(first_unit) {
        set_syminfo_type(own ? "forex" : "crypto");
        set_syminfo_timezone(own ? own->zone : "UTC");
        set_syminfo_session(own ? own->hours : "24x7");
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first bars of the other symbol count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>((first_date - 40) * whole_day));
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t id = 0; id < 2 * asked; ++id)
            if (id % asked >= from)
                register_security_eval(static_cast<int>(id), std::string("TEST:B"), std::string(units[id % asked]),
                                       input_tf_, id < asked, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { now[static_cast<std::size_t>(id)] = bar.close; }
    void clear_security(int) override {}
    double made(std::size_t unit) {
        auto& service = runtime_contexts();
        const std::string timeframe = units[unit];
        const auto handle = service.get_or_create({1 + unit, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), timeframe, true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).shown;
    }
    void on_source_bar(const Bar&) override {
        for (std::size_t unit = from; unit < asked; ++unit) now[2 * asked + unit] = made(unit);
        reads.push_back(now);
    }
};

std::string told(Stamp time) {
    constexpr const char* names[]{"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
    const auto day = time / whole_day, minutes = time % whole_day / minute;
    const auto two = [](Stamp number) { return std::to_string(100 + number).substr(1); };
    return std::string(names[(day + 3) % 7]) + " in week " + std::to_string((day - first_day) / 7 + 1) + ", "
        + two(minutes / 60) + ':' + two(minutes % 60) + " UTC";
}

// The first time from `stamp` on at which a market without a night trades by its hours, on a day off as well.
Stamp by_the_hours(const Market& market, Stamp stamp) {
    int date = static_cast<int>(stamp / whole_day);
    while (!weekday(date) || date * whole_day + market.closes * minute <= stamp) ++date;
    return std::max(stamp, date * whole_day + market.opens * minute);
}

// The chart of a coin has quarters of an hour, and one with a market of its own the days of that market.
bool check(const Market& market, const File& file, bool with_days = true, const Market* own = nullptr) {
    std::vector<Bar> chart;
    std::vector<Stamp> ends;
    for (Stamp time = first_day * whole_day; !own && time < (last_day + 1) * whole_day; time += quarter) {
        chart.push_back({1, 1, 1, 1, 1, time});
        ends.push_back(time + quarter);
    }
    for (const Period& day : own ? on_file(rows_of(*own), own_files[2], 0) : std::vector<Period>{}) {
        chart.push_back(day.bar);
        ends.push_back(day.end);
    }
    const auto rows = rows_of(market);
    const std::string name = std::string("bars of ") + market.name + " " + file.name
        + (with_days ? "" : ", the days not on file") + (own ? std::string(" beside the days of ") + own->name : "");

    Chart host(own, with_days ? 0 : 1);
    bool taken = host.set_symbol_facts("TEST:B", "timezone", market.zone)
        && host.set_symbol_facts("TEST:B", "session", market.hours);
    std::array<std::vector<Period>, asked> periods;
    for (std::size_t unit = host.from; unit < asked; ++unit) {
        periods[unit] = on_file(rows, file, unit);
        if (!with_days) {
            // By the usual hours the day off trades, too.
            Market usual = market;
            usual.off = 0;
            for (const Period& by_hours : on_file(rows_of(usual), file, unit))
                for (Period& period : periods[unit])
                    if (period.bar.timestamp == by_hours.bar.timestamp) period.begins = by_hours.begins;
        }
        // expectation corrected: the stamp -> the opening ahead of it, for dates with their ends, because these show
        // that the days are whole ones (docs/pages/mtf.md).
        const bool night = market.night_opens != 0;
        const int opens = night ? market.night_opens - (market.night_before ? 1440 : 0) : market.opens;
        for (Period& period : periods[unit]) {
            if (file.stamped != Stamped::date || !file.has_ends || market.saturday) break;
            const auto date = static_cast<int>((period.bar.timestamp - file.cut * hour) / whole_day);
            if (night && weekday_before(date) == market.off) continue;
            period.begins = std::min(period.begins, date * whole_day + opens * minute);
        }
        // The thin market has its first trade at midnight, an hour behind its opening. A bar that is cut there looks
        // like a day off, so it comes 23 hours late. A date alone is no opening: without an end it lasts a whole day.
        for (Period& period : periods[unit]) {
            if (!market.quiet || unit != 0 || period.bar.timestamp != market.quiet * whole_day) continue;
            if (file.stamped == Stamped::cut)
                period.begins = (market.quiet + 1) * whole_day + market.opens * minute;
            if (!file.has_ends) period.over = period.end;
        }
        std::vector<Bar> bars;
        std::vector<Stamp> closes;
        for (const Period& period : periods[unit]) {
            bars.push_back(period.bar);
            closes.push_back(period.end);
        }
        taken = taken && host.set_symbol_feed("TEST:B", std::string(units[unit]), bars.data(), closes.data(),
                                              static_cast<int>(bars.size()));
    }
    const std::string timeframe = own ? "1D" : "15";
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!taken || !host.last_error().empty() || host.reads.size() != chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << chart.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < requests; ++request) {
        if (request % asked < host.from) continue;
        const auto& held = periods[request % asked];
        const std::size_t way = request / asked;
        std::size_t wrong = 0, early = 0;
        for (std::size_t i = 0; i < chart.size(); ++i) {
            const Stamp time = chart[i].timestamp;
            // The first day of the chart, or one behind more than a weekend: nothing tells when it had its first price.
            const bool unsure = own && (i == 0 || time - ends[i - 1] > 2 * whole_day);
            double expected = 0;
            for (const Period& period : held) {
                const bool waits_no_more = unsure && period.begins < ends[i]
                    && by_the_hours(market, period.bar.timestamp) <= time;
                if (way == 1 ? period.over <= ends[i] : period.begins <= time || waits_no_more)
                    expected = period.bar.close;
            }
            const double got = host.reads[i][request];
            if (got == expected) continue;
            early += got > expected;
            if (wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << units[request % asked] << "\" " << ways[way]
                      << ", chart bar of " << told(time) << ": expected the one that closes at " << expected
                      << ", got " << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << chart.size() << " chart bars, on " << early
                  << " of them ahead of its time\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const File& file : cut_files) ok &= check(market, file);
        for (const File& file : own_files) ok &= check(market, file);
    }
    ok &= check(with_named_days, own_files[0]);
    for (const Market* market : {&markets[0], &markets[2], &with_a_day_off[1]}) ok &= check(*market, chicago);
    // A file that is cut doesn't tell that the Saturday trades.
    for (const File& file : own_files) ok &= check(with_a_saturday, file);
    for (const Market& market : with_a_day_off) {
        for (const File& file : own_files) ok &= check(market, file);
        for (const bool with_days : {true, false}) {
            for (const File& file : calendar_files) ok &= check(market, file, with_days);
            ok &= check(market, cut_files[0], with_days);
        }
    }
    for (const Market& market : taiwan_with_a_day_off) ok &= check(market, cut_files[0]);
    // The evening in front of the Wednesday is in Thursday's bar, so that one waits for its stamp alone.
    ok &= check(taiwan_with_a_day_off[0], own_files[0]);
    for (const Market& market : taiwan_behind_a_night)
        for (const File& file : {own_files[0], taiwan, cut_files[0]}) ok &= check(market, file);
    for (const Market* market : {&index_with_days_off, &thin_index}) {
        for (const File& file : own_files) ok &= check(*market, file);
        ok &= check(*market, cut_files[0]);
    }
    ok &= check(index_with_a_day_off, berlin, true, &pair_with_a_day_off);
    ok &= check(with_a_day_off[0], calendar_files[0], true, &pair);
    ok &= check(tokyo_with_two_days_off, calendar_files[0], true, &pair_with_a_day_off);
    // The pair trades on the second of the two Mondays.
    ok &= check(index_with_days_off, cut_files[0], true, &pair_with_a_day_off);
    return ok ? 0 : 1;
}
