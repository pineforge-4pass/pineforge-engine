#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// The days on file can come from another source than the rows of the run. Then no price of theirs is one of the rows:
// each lies some ticks beside it, or all of them are adjusted and lie some per cent or one constant distance beside
// them, always on the same side. "Then the shape of each bar says it", and nothing else tells apart two files with the
// same stamps (docs/pages/mtf.md):
// - One is cut there: "each of its bars lasts from its stamp to the next one, and no hours and no list end it sooner".
//   Read by the dates of its stamps each day would show hours before its last price was there.
// - The other one has "the market's own days" and only writes "their dates by that place's clock". Read from stamp to
//   stamp each of them would show hours late, or by the date of its stamp a day early.
// So it is in a market that falls for weeks and in one that rises, on hours with a night of its own, where the cut lies
// in the pause behind that or in the one ahead of it, and for weeks, beside the days of the same source and alone. Days
// that are stamped at a midnight of the exchange or of UTC, which names their date, stay as they are, and so do the
// days of a share's regular hours beside early and late trading. Such a day shows from the first row at its stamp on,
// "as recorded on TradingView", and with the last row of its date (the same page). A file of the same source can have
// only its closes from elsewhere. Then they lie beside the last price of the rows up to the next stamp, and two weeks
// of days are enough, also where no evening reaches a new high or a new low. Where the closes are settlements of the
// afternoon, the highs and the lows tell it. A request always shows the file's own prices, and so do the weeks and the
// two weeks that are made of its days, "each for the date of its first row" (the same page), up to the last one on
// file. Whole days that are stamped in the pause between two of them are the same ones cut there. But the weeks beside
// them go on over the weekend then, into Monday's session. Where Mondays stand still by day, no shape tells that, so
// "the run reads the file by the market's own hours and warns of it once" (the same page). And a file can have the
// highs, the lows and the volumes of the rows, but openings and closes of the exchange's own, as from its auctions.
// Where only a few weeks or months are on file, no shape tells the cut. But each bar has the volume of the rows up to
// the next stamp, and "the warning says that the volumes show the cut" (the same page), also where the first bar begins
// with the data at an opening. Whole days with such prices show with the last row of their date and without a warning,
// whether their volumes are those of the rows, one for each row or none. The dates and the prices are made up. The walk
// of the prices is the same in each run.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int in_a_day = 1440, row_minutes = 30;
constexpr const char* zone = "Etc/GMT+5";
constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 8);
constexpr Stamp at(Stamp date, int minutes) { return (date * in_a_day + minutes + 300) * minute; }

// The hours of a market in minutes from the midnight of a date, below 0 for the evening before it. With a `day_part`
// that evening is the one of the trading date before, and its night ends at 5:00.
struct Market {
    const char* hours;
    int opens, closes, day_part = 0;
};
constexpr Market evening{"1700-1600", -420, 960}, night{"1500-0500,0900-1400:23456", -540, 840, 540};
constexpr Market early{"0400-2000", 240, 1200}, every_night{"1500-0500,0900-1400", -540, 840, 540};
constexpr Market long_pause{"1500-0500,0900-1330:23456", -540, 810, 540};

enum class Holds {
    stamp_to_stamp,  // the rows from its stamp up to the next one
    its_date,        // those of a trading date
    its_evening,     // the same, but the file has them on the date of their evening
    regular_hours,   // those from 9:30 to 16:00
};
enum class Prices {
    ticks,           // each of them one, two or three ticks beside that of the rows
    lower, higher,   // all of them times 0.97 or 1.03
    below, above,    // all of them two days' ranges beside those of the rows
    closes,          // the rows' own ones, but the close lies a tick above the last one
    settlements,     // the rows' own ones, but the close is the price at 14:00
    auctions,        // the rows' own highs and lows, but the opening and the close lie some ticks beside them
};
enum class Filed { days, weeks, both, months };  // months alone, as weeks
enum class Volumes { none, of_rows, one_a_row };  // of a bar on file: none, or what its rows have, or their number
struct Scene {
    const char* name;
    Market market;
    Holds holds;
    int stamp;  // in minutes from the midnight of the date
    Prices prices;
    bool falls = false;
    Filed filed = Filed::days;
    int weeks = 6;
    bool quiet_evenings = false;  // whether no evening leaves the range of the day before it
    bool still_mondays = false;   // whether no price moves by day on a Monday. Then nothing tells the weeks on file
    Volumes volumes = Volumes::none;
};

// A bar on file with the numbers of the row from which it shows with lookahead and of the one with which it is over.
struct Shown {
    Bar bar;
    Stamp date;    // on which the file has it
    Stamp trades;  // the trading date of its first row
    int first, last;
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Shown> days, weeks;    // on file
    std::vector<Shown> joined, pairs;  // the weeks and the two weeks that are made of these days
};

double priced(double price, Prices prices, std::size_t number) {
    constexpr int ticks[]{2, -1, 3, -3, 1, -2, 2};
    const double cents = std::round(price * 100);
    switch (prices) {
        case Prices::ticks:
        case Prices::auctions: return (cents + ticks[number % 7]) / 100;
        case Prices::lower: return std::round(cents * 0.97) / 100;
        case Prices::higher: return std::round(cents * 1.03) / 100;
        case Prices::below: return (cents - 300) / 100;
        case Prices::above: return (cents + 300) / 100;
        default: return price;
    }
}

void add_to(Shown& shown, const Bar& bar, int last) {
    shown.bar.high = std::max(shown.bar.high, bar.high);
    shown.bar.low = std::min(shown.bar.low, bar.low);
    shown.bar.close = bar.close;
    shown.bar.volume += bar.volume;
    shown.last = last;
}

// Weeks, or `count` of them together, made of the days of a file. Two weeks count from the first Monday of the year.
std::vector<Shown> made_of(const std::vector<Shown>& days, int count, Stamp last_friday) {
    const auto period = [count](Stamp date) { return (date - first_monday + 7) / (7 * count); };
    std::vector<Shown> out;
    for (const Shown& day : days) {
        if (!out.empty() && period(out.back().trades) == period(day.trades)) add_to(out.back(), day.bar, day.last);
        else out.push_back(day);
    }
    // The data can end in the middle of two weeks.
    if (period(last_friday) == period(last_friday + 7)) out.back().last = std::numeric_limits<int>::max();
    return out;
}

Data data_of(const Scene& scene) {
    Data out;
    std::uint32_t seed = 7;
    const auto random = [&seed](int below) {
        seed = seed * 1103515245u + 12345u;
        return static_cast<int>((seed >> 16) % static_cast<std::uint32_t>(below));
    };
    int price = 30'000, highest = price + 100, lowest = price - 100;  // in ticks, and the range since the last midnight
    const auto trade = [&](Stamp date, int minutes) {
        if (scene.still_mondays && (date - first_monday) % 7 == 0 && minutes < scene.market.closes) {
            const double still = price / 100.0;
            out.rows.push_back({still, still, still, still, 1, at(date, minutes)});
            return static_cast<int>(out.rows.size());
        }
        const bool quiet = scene.quiet_evenings && minutes >= 960;
        const auto within = [&](int wanted) { return quiet ? std::clamp(wanted, lowest + 1, highest - 1) : wanted; };
        const int open = within(price + random(21) - 10);
        const int close = within(open + random(61) - 30 + (scene.falls ? -2 : 2));
        const int high = within(std::max(open, close) + random(10)), low = within(std::min(open, close) - random(10));
        if (minutes == 0) highest = high, lowest = low;
        highest = std::max(highest, high);
        lowest = std::min(lowest, low);
        price = close;
        // Rising volumes: no two parts of the data have the same.
        const auto number = out.rows.size();
        const auto volume = scene.volumes == Volumes::of_rows ? number
            : scene.volumes == Volumes::none ? number % 5 : 0;
        out.rows.push_back({open / 100.0, high / 100.0, low / 100.0, close / 100.0, 1.0 + static_cast<double>(volume),
                            at(date, minutes)});
        return static_cast<int>(out.rows.size());
    };
    // Which bar on file holds a row, by its date there.
    const auto date_of = [&](Stamp trading_date, Stamp on, int minutes) {
        if (scene.holds == Holds::its_evening) return trading_date - ((trading_date - first_monday) % 7 ? 1 : 3);
        if (scene.holds != Holds::stamp_to_stamp) return trading_date;
        return minutes < scene.stamp ? on - 1 : on;
    };
    std::vector<double> settled;  // of each day on file, or its last price
    const auto file = [&](Stamp trading_date, Stamp on, int minutes) {
        const int number = trade(on, minutes);
        if (scene.holds == Holds::regular_hours && (minutes < 570 || minutes >= 960)) {
            // It is over with its date.
            if (minutes >= 960) out.days.back().last = number;
            return;
        }
        const Bar& row = out.rows.back();
        const auto its = date_of(trading_date, on, minutes);
        if (out.days.empty() || out.days.back().date != its) {
            out.days.push_back({row, its, trading_date, number, number});
            out.days.back().bar.timestamp = at(its, scene.stamp);
            settled.push_back(row.close);
        } else {
            add_to(out.days.back(), row, number);
        }
        if (minutes < 840 || on != its) settled.back() = row.close;
    };
    const Stamp last_date = first_monday + scene.weeks * 7;
    Stamp before = first_monday - 3;  // the trading date before
    for (Stamp date = first_monday; date < last_date; ++date) {
        if ((date - first_monday) % 7 >= 5) continue;
        const auto part = [&](Stamp on, int from, int until) {
            for (int minutes = from; minutes < until; minutes += row_minutes) {
                const int days = minutes < 0 ? -1 : minutes / in_a_day;
                file(date, on + days, minutes - days * in_a_day);
            }
        };
        if (scene.market.day_part) {
            part(before, scene.market.opens + in_a_day, in_a_day + 300);
            part(date, scene.market.day_part, scene.market.closes);
        } else {
            part(date, scene.market.opens, scene.market.closes);
        }
        before = date;
    }
    // The data end ahead of the night that belongs to the last day of a file that is cut ahead of the day part. So
    // that one isn't over.
    if (scene.market.day_part && scene.holds == Holds::stamp_to_stamp && scene.stamp < scene.market.day_part)
        out.days.back().last = std::numeric_limits<int>::max();
    const auto of_rows = out.days;
    const auto file_prices = [&scene](Bar& bar, std::size_t i, double settlement) {
        if (scene.prices == Prices::closes) bar.close = std::round(bar.close * 100 + 1) / 100;
        if (scene.prices == Prices::settlements) bar.close = settlement;
        double* const its[]{&bar.open, &bar.high, &bar.low, &bar.close};
        for (std::size_t j = 0; j < 4; ++j)
            if (scene.prices != Prices::auctions || j == 0 || j == 3)
                *its[j] = priced(*its[j], scene.prices, i * 5 + j * 3);
        bar.high = std::max({bar.high, bar.open, bar.close});
        bar.low = std::min({bar.low, bar.open, bar.close});
        if (scene.volumes == Volumes::none) bar.volume = 0;
    };
    for (std::size_t i = 0; i < out.days.size(); ++i) file_prices(out.days[i].bar, i, settled[i]);
    // The weeks of a file that is cut run from its midnight on a Monday to the next one, with the short day of a Sunday
    // for their last one. The file begins with the first Monday. With prices from auctions a week has those of its own
    // ends, and the highs and the lows of its rows.
    const bool own_ends = scene.prices == Prices::auctions;
    const bool months = scene.filed == Filed::months;
    const auto period = [months](const Shown& one) {
        if (!months) return (one.date - first_monday) / 7;
        Stamp month = 0;
        while (native_calendar::native_civil_days(2029, static_cast<int>(month) + 1, 1) <= one.date) ++month;
        return month;
    };
    for (const Shown& day : own_ends ? of_rows : std::as_const(out.days)) {
        if (!months && day.date < first_monday) continue;
        if (!out.weeks.empty() && period(out.weeks.back()) == period(day)) add_to(out.weeks.back(), day.bar, day.last);
        else out.weeks.push_back(day);
    }
    for (std::size_t i = 0; own_ends && i < out.weeks.size(); ++i) file_prices(out.weeks[i].bar, i, 0);
    // The last week closes with the data "if the data end there and it is made of them: it doesn't wait for a cut in
    // Monday's session" (the same page).
    if (own_ends && !months) out.weeks.back().last = static_cast<int>(out.rows.size());
    // The first month on file can begin with the data, at an opening.
    if (months) out.weeks.front().bar.timestamp = out.rows.front().timestamp;
    out.joined = made_of(out.days, 1, last_date - 3);
    out.pairs = made_of(out.days, 2, last_date - 3);
    return out;
}

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    std::vector<std::vector<Bar>> reads;

    Script(const char* hours, const std::vector<Request>& requests) : asked(requests), now_(requests.size()) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar&) override { reads.push_back(now_); }

    std::vector<Bar> now_;
};

bool check(const Scene& scene) {
    constexpr const char* kinds[]{"some ticks beside the rows", "times 0.97", "times 1.03", "all of them lower",
                                  "all of them higher", "the rows' own, a tick more for the close",
                                  "the rows' own, a settlement for the close",
                                  "the rows' own, some ticks beside for the opening and the close"};
    const bool own_ends = scene.prices == Prices::auctions;
    const auto name = std::string(scene.name) + " beside " + scene.market.hours + ", prices "
        + kinds[static_cast<std::size_t>(scene.prices)] + (scene.falls ? ", falling" : ", rising")
        + (scene.filed == Filed::both ? ", weeks on file, too" : scene.filed == Filed::weeks ? ", weeks alone"
           : scene.filed == Filed::months ? ", months alone" : "")
        + (scene.volumes == Volumes::of_rows ? ", volumes of the rows"
           : scene.volumes == Volumes::one_a_row ? ", a volume of one for each row" : "")
        + ", " + std::to_string(scene.weeks) + " weeks";
    const bool with_days = scene.filed == Filed::days || scene.filed == Filed::both;
    const char* const longer = scene.filed == Filed::months ? "M" : "W";
    const auto data = data_of(scene);
    std::vector<Request> asked;
    for (const bool ahead : {false, true}) {
        if (ahead && own_ends) continue;  // here it is about the last price of each bar
        if (with_days) asked.push_back({"D", ahead});
        asked.push_back({longer, ahead});
        if (scene.filed == Filed::days) asked.push_back({"2W", ahead});
    }
    Script script(scene.market.hours, asked);
    const auto beside = [&](const char* timeframe, const std::vector<Shown>& filed) {
        std::vector<Bar> bars;
        for (const Shown& one : filed) bars.push_back(one.bar);
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    if ((!with_days || beside("D", data.days)) && (scene.filed == Filed::days || beside(longer, data.weeks)))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "30", "30");
    if (!script.last_error().empty() || script.reads.size() != data.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << data.rows.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto same = [](const Bar& one, const Bar& other) {
        return one.open == other.open && one.high == other.high && one.low == other.low && one.close == other.close;
    };
    const std::string warnings = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    // Fewer than five weeks or months alone on file don't tell by their shape where they are cut. Their volumes do.
    const bool by_volumes = own_ends && scene.holds == Holds::stamp_to_stamp && !with_days && data.weeks.size() < 5;
    if (scene.still_mondays || by_volumes) {
        const char* const words = !by_volumes
            ? "file of weeks stamps each week at 19:00 UTC, not where its first day opens"
            : scene.filed == Filed::months ? "file of months cuts each month at 12:00 UTC, as its volumes show"
            : "file of weeks cuts each week at 12:00 UTC, as its volumes show";
        if (warnings.find(words) != std::string::npos) return true;
        std::cerr << "FAIL [" << name << "]: expected the words '" << words << "', got " << warnings << '\n';
        return false;
    }
    // The run warns of a file only "where the shapes say nothing" (the same page), and in the others they tell it.
    bool ok = warnings.find("days_cut_elsewhere") == std::string::npos;
    if (!ok) std::cerr << "FAIL [" << name << "]: expected no warning of the file, got " << warnings << '\n';
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const char unit = asked[i].timeframe[0];
        const auto& all = unit == 'D' ? data.days : unit == '2' ? data.pairs
            : scene.filed == Filed::days ? data.joined : data.weeks;
        // Which bar has these prices, or -1. No two of them have the same four.
        const auto number_of = [&](const Bar& bar) {
            for (std::size_t one = 0; one < all.size(); ++one)
                if (same(all[one].bar, bar)) return static_cast<int>(one);
            return -1;
        };
        std::size_t early = 0, late = 0, others = 0;
        std::string first;
        for (std::size_t row = 0; row < script.reads.size(); ++row) {
            const int number = static_cast<int>(row) + 1;
            int expected = -1;
            for (std::size_t one = 0; one < all.size(); ++one)
                if ((asked[i].ahead ? all[one].first : all[one].last) <= number) expected = static_cast<int>(one);
            // The data can begin inside the first one. The weeks on file begin behind that.
            const int whole = !own_ends || scene.filed == Filed::days || unit == 'D' ? 2 : unit == 'M' ? 1 : -1;
            if (expected < whole) continue;
            const int got = number_of(script.reads[row][i]);
            if (got == expected) continue;
            ++(got < 0 ? others : got > expected ? early : late);
            if (first.empty())
                first = "on row " + std::to_string(number) + " expected bar " + std::to_string(expected) + ", got "
                    + std::to_string(got);
        }
        if (first.empty()) continue;
        ok = false;
        std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                  << (asked[i].ahead ? " with lookahead" : "") << ": " << first << "; " << early << " rows too early, "
                  << late << " late and " << others << " with other prices, of " << script.reads.size() << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    constexpr Prices beside[]{Prices::ticks, Prices::lower, Prices::higher, Prices::below, Prices::above};
    std::vector<Scene> scenes;
    for (const bool falls : {false, true})
        for (const Prices prices : beside) {
            scenes.push_back({"days cut at midnight", evening, Holds::stamp_to_stamp, 0, prices, falls});
            scenes.push_back({"dates at midnight", evening, Holds::its_date, 0, prices, falls});
            scenes.push_back({"dates at midnight in UTC", evening, Holds::its_date, -300, prices, falls});
        }
    for (const bool falls : {false, true}) {
        scenes.push_back({"days cut at 11:00", evening, Holds::stamp_to_stamp, 660, Prices::ticks, falls});
        scenes.push_back({"days cut in the pause", night, Holds::stamp_to_stamp, 420, Prices::ticks, falls});
        for (const Prices prices : {Prices::closes, Prices::ticks})
            scenes.push_back({"cut ahead of the night", every_night, Holds::stamp_to_stamp, 870, prices, falls,
                              Filed::both});
        scenes.push_back({"dates at 1:00", evening, Holds::its_date, 60, Prices::ticks, falls});
        scenes.push_back({"dates at 11:00 a day before", evening, Holds::its_date, -780, Prices::ticks, falls});
        scenes.push_back({"regular hours", early, Holds::regular_hours, 570, Prices::ticks, falls});
        for (const Filed filed : {Filed::both, Filed::weeks})
            scenes.push_back({"cut at midnight", evening, Holds::stamp_to_stamp, 0, Prices::ticks, falls, filed, 12});
        scenes.push_back({"two weeks of days cut at midnight", evening, Holds::stamp_to_stamp, 0, Prices::closes, falls,
                          Filed::days, 2, true});
        scenes.push_back({"days cut at midnight", evening, Holds::stamp_to_stamp, 0, Prices::settlements, falls});
        scenes.push_back({"whole days dated at 14:00", long_pause, Holds::its_evening, 840, Prices::ticks, falls,
                          Filed::both, 12, false, true});
        const auto between = [&](Filed filed, int weeks) {
            scenes.push_back({"cut between the night and the day", night, Holds::stamp_to_stamp, 420, Prices::auctions,
                              falls, filed, weeks, false, false, Volumes::of_rows});
        };
        for (const Filed filed : {Filed::days, Filed::weeks, Filed::both})
            for (const int weeks : {2, 3, 12}) between(filed, weeks);
        between(Filed::months, 16);
        scenes.push_back({"whole weeks dated at 7:00", night, Holds::its_date, 420, Prices::auctions, falls,
                          Filed::weeks, 2, false, false, Volumes::of_rows});
        for (const Volumes volumes : {Volumes::of_rows, Volumes::one_a_row, Volumes::none})
            scenes.push_back({"whole days dated at 7:00", night, Holds::its_date, 420, Prices::auctions, falls,
                              Filed::both, 12, false, false, volumes});
    }
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}
