#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The last chart bar in front of a weekend also ends requested bars, and it shows its own close for each of them. A run
// over all bars knows the next row there. A live run doesn't know it and has to show the same, whether its rows come
// whole or as single trades, and whether it is told the time at each close or not.
//
// Within the day: "1500-0500U0845-1345:23456" joins a night to the day part behind it, so a requested bar counts on
// over the break between them. The named days leave out the Saturday. Behind Friday's night nothing more trades on that
// day, so a bar that reaches into the break is over with the night. From whole rows it came with Monday's first one.
//
// Days and weeks: "1900-0745,0830-1320" names no days. In front of a Monday it leaves two evenings open, Friday's and
// Sunday's, and here Sunday's trades. A week, and a bar of several days that ends with the Friday, is over with the
// last row of that Friday. From single trades it came with the first one of Sunday's evening.
//
// The dates and the prices are made up: the k-th row trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
// A Monday, a Wednesday and a Tuesday. The live run goes over one weekend, and with the Friday in front of it, 22
// November, the bars of two days, of three days and of two weeks end as well.
constexpr Stamp first_date = on(11, 4), live_from = on(11, 20), last_date = on(11, 26);
const std::vector<const char*> requests{"45", "75", "90", "180", "240", "1D", "2D", "3D", "1W", "2W"};

struct Market {
    const char *hours, *zone;
    int behind;                              // UTC, in minutes
    std::vector<std::pair<int, int>> parts;  // of a trading day, in minutes from the midnight of its date
    bool on_friday;                          // the night of a Monday trades on Friday's evening, else on Sunday's
    std::size_t first, end;                  // the requests that have a bar which is over in front of that weekend
};
const std::vector<Market> markets{
    {"1500-0500U0845-1345:23456", "Etc/GMT-8", -480, {{-540, 300}, {525, 825}}, true, 0, 5},
    {"1900-0745,0830-1320", "America/Chicago", 360, {{-300, 465}, {510, 800}}, false, 5, 10},
};

// Rows of 5 minutes.
struct Rows {
    std::vector<Bar> all;
    std::vector<Stamp> closes;  // the close behind this row, or 0
    std::size_t known = 0;      // so many come before the live run begins
};
Rows rows_of(const Market& market) {
    Rows rows;
    for (Stamp date = first_date; date <= last_date; ++date) {
        const auto weekday = (date + 3) % 7;
        if (weekday > 4) continue;
        if (date == live_from) rows.known = rows.all.size();
        for (const auto& [from, until] : market.parts) {
            const Stamp day = market.on_friday && from < 0 && weekday == 0 ? date - 2 : date;
            for (int at = from; at < until; at += 5) {
                const double price = static_cast<double>(rows.all.size() + 1);
                rows.all.push_back({price, price, price, price, 1, (day * 1440 + at + market.behind) * minute});
                rows.closes.push_back(0);
            }
            rows.closes.back() = (day * 1440 + until + market.behind) * minute;
        }
    }
    return rows;
}

struct Look {
    Stamp time;
    double close;
    std::vector<double> requested;  // the close of each request's last whole bar
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<Look> looks;  // on each chart bar
    explicit Script(const Market& market) : now_(requests.size()) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
            register_security_eval(static_cast<int>(i), requests[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override { looks.push_back({bar.timestamp, bar.close, now_}); }
    std::vector<double> now_;
};

enum Way { WholeRows, Trades, TradesAndTime };
constexpr const char* ways[]{"from whole rows", "from single trades", "from single trades and the time"};

// Whether the live run took every row.
bool play(Script& live, const Rows& rows, const char* chart, Way way) {
    bool goes = live.stream_begin(rows.all.data(), static_cast<int>(rows.known), "5", chart);
    std::uint64_t number = 0;
    for (std::size_t i = rows.known; goes && i < rows.all.size(); ++i) {
        const Bar& row = rows.all[i];
        goes = way == WholeRows ? live.stream_push_bar(row)
                                : live.stream_push_tick({row.timestamp, ++number, row.close, row.volume});
        if (goes && way == TradesAndTime && rows.closes[i]) goes = live.stream_advance_time(rows.closes[i]);
    }
    return goes;
}

// By the clock of the market.
std::string when(const Market& market, Stamp time) {
    const Stamp local = time / minute - market.behind;
    const auto date = native_calendar::native_civil_date(local / 1440);
    const auto two = [](Stamp number) { return (number < 10 ? "0" : "") + std::to_string(number); };
    return two(date.month) + "-" + two(date.day) + " " + two(local % 1440 / 60) + ":" + two(local % 60);
}

bool check(const Market& market, const char* chart) {
    bool ok = true;
    const auto say = [&](const std::string& run, const std::string& what) {
        std::cerr << "FAIL [" << market.hours << ", chart \"" << chart << "\", " << run << "]: " << what << '\n';
        ok = false;
    };
    const auto rows = rows_of(market);
    Script finished(market);
    finished.run(rows.all.data(), static_cast<int>(rows.all.size()), "5", chart);
    if (!finished.last_error().empty() || finished.looks.size() < 2) {
        say("all bars at once", "it stops: " + finished.last_error());
        return false;
    }
    // The first chart bar behind the weekend. The one in front of it ends these requested bars.
    std::size_t monday = finished.looks.size() - 1;
    while (monday > 1 && finished.looks[monday].time - finished.looks[monday - 1].time < 1440 * minute) --monday;
    const Look& last = finished.looks[monday - 1];
    for (std::size_t k = market.first; k < market.end; ++k)
        if (last.requested[k] != last.close)
            say("all bars at once", std::string("on ") + when(market, last.time) + " the last whole bar of \""
                + requests[k] + "\" closes at " + std::to_string(last.requested[k]) + ", expected "
                + std::to_string(last.close));

    for (const Way way : {WholeRows, Trades, TradesAndTime}) {
        Script live(market);
        if (!play(live, rows, chart, way)) {
            say(ways[way], "it stops: " + live.last_error());
            continue;
        }
        // Without the time the last trade doesn't end its chart bar.
        const auto count = live.looks.size(), most = finished.looks.size();
        if (count > most || count + 1 < most) {
            say(ways[way], std::to_string(count) + " chart bars, expected " + std::to_string(most));
            continue;
        }
        for (std::size_t k = 0; k < requests.size(); ++k)
            for (std::size_t i = 0; i < count; ++i) {
                const Look &is = live.looks[i], &want = finished.looks[i];
                if (is.time == want.time && is.close == want.close && is.requested[k] == want.requested[k]) continue;
                say(ways[way], std::string("on ") + when(market, is.time) + " the last whole bar of \"" + requests[k]
                    + "\" closes at " + std::to_string(is.requested[k]) + ", expected "
                    + std::to_string(want.requested[k]) + " on " + when(market, want.time));
                break;
            }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const char* const chart : {"5", "15"}) ok &= check(market, chart);
    return ok ? 0 : 1;
}
