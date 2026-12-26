#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

// Round the clock, as on 1700-1700, each day opens where the one before it closes. So the closing print in front of a
// day off is stamped at the very time at which the day off would open. It is of the day that ends there: "a bar is the
// print only in front of a date without trading, such as a Saturday: the one at Friday's close belongs to Friday, to
// its week and to its month" (docs/pages/mtf.md).
//
// The requested bar behind the day off has the time of this print. A live run took that time for the print itself, and
// so for a time inside the bar before. A "2W" behind a Friday off, or a "3D" behind a Wednesday off, was over then with
// the next chart bar that had a row missing, and stayed wrong for a week. And with lookahead the new day, or the new
// week, went into the place of the one before it, so the averages of the request lacked that one.
//
// On each chart bar a live run reads what the finished run reads: of a request without lookahead its last whole bar,
// and of one with lookahead close[1] and ta.sma(close, 3)[1]. It does so with a print at the last close of each trading
// day, with one in front of each break and with none, and whether the hours write Monday apart or not. Behind a Monday
// off no bar has the time of a print, for there the trading has ended on Friday.
//
// NOT ASKED HERE: the time of the requested bar behind the day off. Both runs still show that of the print.
//
// The rows are of 30 minutes. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr int monday = 20'010;                       // 14 October 2024 in days from 1 January 1970
constexpr int step = 30, opens = -420, ends = 1020;  // a date trades from 17:00 on the evening before it to 17:00
constexpr int first_date = monday - 70, live_date = monday - 7, last_date = monday + 18;
constexpr Stamp at(int date, int minutes) { return date * whole_day + minutes * minute; }  // by UTC
constexpr int written(int date) { return 20241014 + date - monday; }                       // in October

struct Scene {
    const char* hours;
    int off;     // the run is told that this date is off
    int prints;  // its closing_prints. At 0 the feed sends none
    const char* chart;
    bool trades(int date) const { return (date + 3) % 7 < 5 && date != off; }
};

struct Rows {
    std::vector<Bar> all;
    std::size_t live = 0;    // from here on they come to the live run one by one
    std::size_t behind = 0;  // the first one behind the day off
};
Rows rows_of(const Scene& scene) {
    Rows rows;
    const auto price = [&] {
        const auto k = static_cast<long long>(rows.all.size() + 1);
        return 1000.0 + static_cast<double>((k * 7919 + k / 7 * 131) % 997);
    };
    for (int date = first_date; date <= last_date; ++date) {
        if (!scene.trades(date)) continue;
        if (date == live_date) rows.live = rows.all.size();
        if (date > scene.off && !rows.behind) rows.behind = rows.all.size();
        for (int time = opens; time < ends; time += step) {
            const double one = price();
            rows.all.push_back({one, one + 1, one - 1, one + 0.5, 2, at(date, time)});
        }
        // Where the next date trades, the row at this close is the first one of that date, and no print.
        if (!scene.prints || scene.trades(date + 1)) continue;
        const double last = price();
        rows.all.push_back({last, last, last, last, 1, at(date, ends)});
    }
    return rows;
}

struct Request {
    const char* timeframe;
    bool lookahead;
    std::array<const char*, 2> reads;
};
constexpr std::array<const char*, 2> last_whole{"close", "volume"}, before{"close[1]", "ta.sma(close, 3)[1]"};
constexpr std::array<Request, 4> requests{
    {{"2W", false, last_whole}, {"3D", false, last_whole}, {"1D", true, before}, {"1W", true, before}}};
constexpr std::size_t one_day = 2;  // its place among them

using Pair = std::array<double, 2>;
struct Look {
    Stamp time;  // of the chart bar
    std::array<Pair, requests.size()> reads;
};

// What a converted script keeps of a request.
struct Kept {
    Pair read{none, none}, over{none, none};
    ta::SMA average{3};
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    bool told = false;  // of the day off

    explicit Script(const Scene& scene) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        if (scene.prints) set_syminfo_metadata("closing_prints", scene.prints);
        told = add_session_holiday(written(scene.off));
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests.size(); ++i)
            register_security_eval(static_cast<int>(i), std::string(requests[i].timeframe), input_tf_,
                                   requests[i].lookahead, false);
    }
    // [1] is what the last bar that is over has left. An average takes a new bar of the request into a new place, and
    // the one that still runs into its own.
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        auto& kept = kept_[static_cast<std::size_t>(id)];
        if (!requests[static_cast<std::size_t>(id)].lookahead) {
            if (whole) kept.read = {bar.close, bar.volume};
            return;
        }
        const double average = security_series_slot_is_new(id) ? kept.average.compute(bar.close)
                                                               : kept.average.recompute(bar.close);
        kept.read = kept.over;
        if (whole) kept.over = {bar.close, average};
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override {
        Look look{bar.timestamp, {}};
        for (std::size_t i = 0; i < requests.size(); ++i) look.reads[i] = kept_[i].read;
        looks.push_back(look);
    }

private:
    std::array<Kept, requests.size()> kept_;
};

std::string when(Stamp time) {
    const auto clock = time % whole_day / minute;
    return "day " + std::to_string(time / whole_day - monday) + ", " + std::to_string(clock / 60)
        + (clock % 60 < 10 ? ":0" : ":") + std::to_string(clock % 60);
}

bool check(const Scene& scene) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.hours << ", " << written(scene.off) << " off, closing_prints " << scene.prints
                  << ", chart \"" << scene.chart << "\"]: " << what << '\n';
        return false;
    };
    const auto rows = rows_of(scene);
    const auto& all = rows.all;
    const auto width = std::to_string(step);
    Script finished(scene), live(scene);
    if (!finished.told || !live.told) return say("the run doesn't take the day off");
    finished.run(all.data(), static_cast<int>(all.size()), width, scene.chart);
    if (!finished.last_error().empty()) return say("the finished run stops: " + finished.last_error());
    bool goes = live.stream_begin(all.data(), static_cast<int>(rows.live), width, scene.chart);
    for (std::size_t i = rows.live; goes && i < all.size(); ++i) goes = live.stream_push_bar(all[i]);
    if (!goes || !live.stream_end(false)) return say("the live run stops: " + live.last_error());

    // The rows can end inside the last chart bar. Only the finished run shows it.
    const auto count = live.looks.size(), most = finished.looks.size();
    if (count == 0 || (most != count && most != count + 1))
        return say(std::to_string(most) + " finished bars and " + std::to_string(count) + " live ones");

    // On the first trading day behind the day off close[1] is the last price in front of it.
    const Stamp next = all[rows.behind].timestamp;
    const double close = all[rows.behind - 1].close;
    bool ok = true;
    for (const Look& look : finished.looks) {
        const double got = look.reads[one_day][0];
        if (look.time < next || look.time >= next + whole_day || got == close) continue;
        ok = say("the finished run has close[1] of \"1D\" at " + std::to_string(got) + " on " + when(look.time)
                 + ", expected " + std::to_string(close));
        break;
    }
    for (std::size_t i = 0; i < requests.size(); ++i)
        for (std::size_t value = 0; value < 2; ++value)
            for (std::size_t bar = 0; bar < count; ++bar) {
                const Look &want = finished.looks[bar], &is = live.looks[bar];
                const double one = want.reads[i][value], other = is.reads[i][value];
                if (want.time == is.time && (one == other || (std::isnan(one) && std::isnan(other)))) continue;
                ok = say(std::string(requests[i].reads[value]) + " of \"" + requests[i].timeframe + "\""
                         + (requests[i].lookahead ? " with lookahead" : "") + " is " + std::to_string(other)
                         + " in the live run on " + when(is.time) + ". The finished run has " + std::to_string(one)
                         + " on " + when(want.time));
                break;
            }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const hours : {"1700-1700:23456", "1700-1700:3456|1700F-1700:2"})
        for (const int off : {monday, monday + 2, monday + 4})  // a Monday, a Wednesday and a Friday
            for (const int prints : {0, 1, 2})
                for (const char* const chart : {"30", "120"}) ok &= check({hours, off, prints, chart});
    return ok ? 0 : 1;
}
