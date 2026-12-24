#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can have the days from one midnight to the next of a market whose day begins in the evening: from midnight to
// midnight UTC, by the exchange's clock or by that of another place. On a Sunday such a day has only the first hours of
// Monday's session, and "it counts with that session, whichever place's midnight cuts the days" (docs/pages/mtf.md). So
// a week, two weeks and a month that are made of these days begin with the Sunday, and the week, the two weeks or the
// month before end without it, also where the Sunday is the last date of its month. That is so on hours with a close
// between two days and without one, with a list of all trading days and without one, on charts of an hour, of days that
// the run joins from hours and of such days themselves, where the file's own weeks and months stand beside these, too,
// and for a request in the script's text as for one that the script makes while it runs. But "weeks or months on file
// that are cut at the same midnight end with that evening" (the same page), and two weeks are made of two of them then:
// none of these is over with the Friday, before its last price. But a month that ends with a Friday is over with it:
// the Sunday behind it is the first day of the next one. Where the prices of the run's bars show how the file is cut, a
// requested day "lasts from its stamp to the next one" (the same page) on a chart of an hour, so it never shows ahead
// of its last price. Nor does the bar for a chart's own day that the run joins from hours, if the script asks for it
// while it runs. A Sunday's short day and Monday's are one such bar, and it is over with Monday's, behind that day.
// A file can cut its days where the market opens in winter, and then the first Sunday of summer has
// the first short day, with an opening for its stamp. A month can end with a Monday, and it isn't over with the Sunday
// in front of it. The data begin with a Sunday's evening, and the file stamps that day ahead of them. The first week
// has all of its trading in them, so it shows, too. And so do the first two weeks that are made of weeks on file,
// although the first of these is cut long before: they begin with the first day on file. A market can have a night
// apart from its day, and a Monday's opens on the Sunday or already on the Friday. All that lies between Friday's day
// and Monday's is Monday's there. So a day that a file cuts inside that stretch begins the week, too. Another market
// trades on every date. Midnight of a place ahead of it lies on its Sunday, and so does the stamp of a week on file
// that begins there. All of that week but an hour lies behind the Sunday, so two weeks are made of the same ones as in
// any other file. The list of all trading days can leave out a Monday. The day that the file cuts there has only the
// first hours of Tuesday's session then, and that week begins with it: it is no week of its own. Nor is the day of a
// Sunday where the hours have a Monday's night on the Friday and the list has it on the Sunday. That is so, too, where
// the file's own weeks are the rows of the chart: each has the stamp of that day, also at midnight of the exchange, and
// two weeks and a month are made of the days beside them. These can also come as a second feed, and none of the last
// week's days is left out. So they can beside a chart of the file's own months. One of these can have its first trading
// behind a weekend, and the next one can begin with the Sunday that ends it, with a stamp that lies on the Saturday by
// the winter's clock. Each is a month of its own, and the run takes them. The first day on file can have a Monday's
// night on the Friday alone and lie in front of the whole list: that Monday's week and month begin with it, too, and
// not those of the Friday. Nothing shows before the first of them is over. The list can end with the data. The last
// week on file begins with such a night, too, and it goes on up to its Friday all the same. A file can cut its months
// inside the last session of the one before, at the midnight of a place far ahead. A month on file begins with the day
// of its stamp there, whichever month
// the hours give that day. A file can begin inside a week and a month, and its first bars are the last days of these
// alone, or the last day. "`2M` is made of two months. It ends with the last of them, at any hour at which the file
// cuts it" (the same page). So such a piece ends the two weeks or the two months in which it lies, however many of its
// hours the exchange counts for the next ones. The last month on file can begin with a Sunday, the last date of the
// month before, and it goes on up to the end of the data all the same. A week that the run joins from such days shows
// this month from the Sunday on, too, if it is asked with lookahead. "Some files leave this short day out. Then the
// evening belongs to Monday's bar, and Friday's ends on Friday, if its volume, or its high, low and close, are those of
// the rows up to there" (the same page). So does the week or the month that ends with this Friday, and nothing from
// behind it shows in them. It is the same with the first hours behind a Monday off. A Friday that has the evening
// itself lasts to Monday's stamp. The data begin ahead of the first bar of such a file, and of this one only its end is
// compared. With lookahead "it shows from the first chart bar that opens then or later" if its stamp is no midnight
// (the same page). The bar in front of each, which `[1]` reads in the request, is that of the period before. The data
// can begin an hour ahead of a file of weeks and months, or some days. "If the run's bars begin ahead of the file and
// the file begins in the middle of a session, its first bar also holds what they trade there in the same day, week or
// month" (the same page). So no piece ahead of the file stands alone as a finished bar. A bar on file keeps its own
// prices, and two of them together have those of the run's bars.
// The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 1);
constexpr bool sunday(Stamp date) { return (date - first_monday) % 7 == 6; }

// From a Monday to a Friday. Midnight at the exchange is 5 hours behind that of UTC, and 4 from the date on at which
// the clocks go forward, a Sunday. In winter they go `back` on that date.
struct Dates {
    const char* zone;
    Stamp first, last, forward;
    bool back = false;
    bool inside = false;  // whether the data and the file begin inside a week and a month, with a day of the file
    Stamp filed_from = 0;  // its first date, where the data begin ahead of the file

    constexpr int behind_utc(Stamp date) const { return (date < forward) != back ? 5 : 4; }
};
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp in_january(int day) { return native_calendar::native_civil_days(2030, 1, day); }
// October begins with a Monday, December with a Saturday, and April and December end with a Monday.
constexpr Dates autumn{"Etc/GMT+5", in_2029(9, 3), in_2029(12, 14), in_2029(12, 31)};
constexpr Dates to_october{autumn.zone, autumn.first, in_2029(10, 31), autumn.forward};
constexpr Dates spring{"America/New_York", in_2029(2, 5), in_2029(5, 4), in_2029(3, 11)};
constexpr Dates winter{"America/New_York", in_2029(10, 1), in_january(11), in_2029(11, 4), true};
// October ends on a Wednesday, and the next Friday ends the second of two weeks.
constexpr Dates three_days{autumn.zone, in_2029(10, 29), in_january(11), in_january(31), false, true};
constexpr Dates last_day{autumn.zone, in_2029(10, 31), in_january(11), in_january(31), false, true};
constexpr Dates a_friday{autumn.zone, in_2029(11, 2), in_january(11), in_january(31), false, true};
constexpr Dates an_hour_ahead{autumn.zone, in_2029(10, 29), in_january(11), in_january(31), false, true,
                              in_2029(10, 29)};
constexpr Dates two_days_ahead{autumn.zone, in_2029(10, 29), in_january(11), in_january(31), false, true,
                               in_2029(10, 31)};
// November begins with a Saturday and ends with a Sunday, and the clocks go back on its first one.
constexpr Dates november_2031{"America/New_York", native_calendar::native_civil_days(2031, 10, 1),
                        native_calendar::native_civil_days(2032, 1, 9), native_calendar::native_civil_days(2031, 11, 2),
                        true};

// The hours of the market, and the midnight that cuts the days of its file.
struct Scene {
    const char* hours;
    int opens;  // on the evening before the date of the session
    const char* midnight;
    int cut;     // when each day of the file begins, in hours behind midnight UTC
    bool dates;  // whether a stamp there names the date: at midnight UTC and by the exchange's clock
    const Dates& when;
    int closes = 17;
    // Such a night lies apart from its day, and for a Monday it can be Friday's.
    int night_ends = 17, day_opens = 17;
    bool friday_night = false;
    bool every_date = false;  // whether it trades on a weekend, too
    Stamp off = 0;            // a date on which nothing trades
    // One time by UTC can be midnight at the exchange in summer alone, or in winter alone. It cuts the file all the
    // year, and the data can begin in the other half.
    bool half_a_year = false;

    bool night_apart() const { return night_ends < day_opens; }
    // Whether each day of the file begins behind the close. Then it has one session, and a Monday's two parts lie in
    // two such days.
    bool behind_close() const { return friday_night && cut - when.behind_utc(when.first) >= closes; }
};

struct Data {
    std::vector<Bar> hours, days;
    std::vector<Stamp> dates;  // of these days, by the clock that cuts them, or that of the one session in each
    SessionDates list;
};
Data data_of(const Scene& scene) {
    const Dates& dates = scene.when;
    const auto midnight = [&](Stamp date) { return (date * 24 + dates.behind_utc(date)) * hour; };
    const int cut = scene.cut;
    Stamp before = 0;  // the day of the file in front
    Data out;
    for (Stamp date = dates.first; date <= dates.last; ++date) {
        const Stamp weekday = (date - first_monday) % 7;
        if ((weekday > 4 && !scene.every_date) || date == scene.off) continue;
        const Stamp evening = date - (scene.friday_night && weekday == 0 ? 3 : 1);
        const Stamp from = midnight(evening) + scene.opens * hour, until = midnight(date) + scene.closes * hour;
        const Stamp pause = midnight(evening + 1) + scene.night_ends * hour;
        const Stamp goes_on = midnight(date) + scene.day_opens * hour;
        out.list.emplace_back(from, until);
        for (Stamp at = from; at < until; at += hour) {
            if (pause <= at && at < goes_on) continue;
            if (dates.inside && !dates.filed_from && out.hours.empty() && (at - cut * hour) % day_ms) continue;
            const auto number = static_cast<double>(out.hours.size() + 1);
            const Bar row{number, number, number, number, 1, at};
            out.hours.push_back(row);
            const auto in_file = (at - cut * hour) / day_ms;
            if (in_file < dates.filed_from) continue;
            if (out.days.empty() || before != in_file) {
                before = in_file;
                out.dates.push_back(scene.behind_close() ? date : in_file);
                out.days.push_back(row);
                out.days.back().timestamp = in_file * day_ms + cut * hour;
                continue;
            }
            out.days.back().high = out.days.back().close = number;
            out.days.back().volume += 1;
        }
    }
    return out;
}
// The same days in a file that has no bar for a Sunday or for a date off. The bar before can have these hours itself.
Data without_short_days(const Data& data, Stamp off, bool with_friday) {
    Data out;
    for (std::size_t i = 0; i < data.days.size(); ++i) {
        const Bar& day = data.days[i];
        if (!sunday(data.dates[i]) && data.dates[i] != off) {
            out.days.push_back(day);
            out.dates.push_back(data.dates[i]);
        } else if (with_friday && !out.days.empty()) {
            out.days.back().high = out.days.back().close = day.close;
            out.days.back().volume += day.volume;
        }
    }
    return out;
}

// Which day, week, two weeks of the year, month or two months hold a day of the file. A Sunday counts with Monday or
// ends them. They count "in each year: weeks from its first Monday, where the days before it belong to the last bar of
// the year before, and months from its January" (docs/pages/native-engine.md). So a 53rd week is alone. "1D" stands for
// a chart's own days here.
Stamp period(const std::string& timeframe, Stamp date, bool sunday_ends) {
    if (timeframe == "D") return date;
    if (timeframe == "1D") return sunday(date) ? date + 1 : date;
    if (sunday(date) && !sunday_ends) ++date;
    const Stamp monday = date - (date - first_monday) % 7;
    if (timeframe == "W") return monday;
    const Stamp month = native_calendar::native_civil_date(date).month;
    if (timeframe != "2W") return timeframe == "M" ? month : (month + 1) / 2;
    const Stamp year = native_calendar::native_civil_date(monday).year;
    return year * 100 + (monday - native_calendar::native_civil_days(year, 1, 1)) / 14;
}
// The bars that these days make. Each has the stamp of its first day.
std::vector<Bar> made_of_days(const Data& data, const std::string& timeframe, bool sunday_ends) {
    std::vector<Bar> out;
    Stamp before = 0;
    for (std::size_t i = 0; i < data.days.size(); ++i) {
        const Bar& day = data.days[i];
        const auto its = period(timeframe, data.dates[i], sunday_ends);
        if (out.empty() || its != before || timeframe == "D") {
            out.push_back(day);
        } else {
            out.back().high = out.back().close = day.close;
            out.back().volume += day.volume;
        }
        before = its;
    }
    return out;
}
// The weeks or the months of a file that cuts them at its midnight. The first one is cut ahead of the data, unless the
// file begins `inside`, and a month that begins with a weekend ahead of its first day.
std::vector<Bar> cut_there(const Data& data, const std::string& timeframe, bool inside) {
    auto bars = made_of_days(data, timeframe, true);
    std::size_t day = 0;
    for (Bar& bar : bars) {
        while (data.days[day].timestamp != bar.timestamp) ++day;
        if (inside && !day) continue;
        auto date = data.dates[day];
        while (period(timeframe, date - 1, true) == period(timeframe, date, true)) --date;
        bar.timestamp -= (data.dates[day] - date) * day_ms;
    }
    return bars;
}

struct Request {
    std::string timeframe;
    bool ahead;  // with lookahead
};
// The numbers of the first and the last hour of a bar.
using Held = std::pair<int, int>;
Held held(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }
// The bar that a request has come to, and the one in front of it, which `[1]` reads there. One that isn't complete
// comes again.
struct Series {
    Bar now{}, front{};
    bool over = true;

    void add(const Bar& bar, bool complete) {
        if (over) front = now;
        now = bar;
        over = complete;
    }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Series>> reads;
    std::vector<Held> rows;  // of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Series series, value;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                series.add(bar, complete);
                if (complete || cursor.lookahead_on) value = series;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* zone, const char* hours, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), series_(requests.size()), now_(requests.size()) {
        set_syminfo_type("forex");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        series_[place].add(bar, complete);
        if (complete || asked[place].ahead) now_[place] = series_[place];
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.push_back(held(bar));
    }

    std::vector<Series> series_, now_;
};

// The last three are charts of weeks and of months: one joins weeks from such days, the others have the file's weeks or
// its months for their rows.
enum class Chart { hours, joined_days, days, joined_weeks, own_weeks, own_months };
// Three have weeks and months that are cut at that midnight, too, without their days and with them. The third of them
// has no days either, and it begins inside a week and a month. The last two show their cut, but leave the short day of
// a Sunday or of a date off out. In the very last one the bar before has these hours. One has the months alone, and one
// has the days, but as the run's second feed.
enum class File {
    shows_its_cut, only_stamps, none, weeks_and_months, months, second_feed, weeks_cut_there, all_cut_there,
    begins_inside, no_short_days, with_friday
};

bool check(const Data& data, const Scene& scene, Chart chart, File file, bool listed, bool during) {
    const bool leaves_out = file == File::no_short_days || file == File::with_friday;
    const Data other = leaves_out ? without_short_days(data, scene.off, file == File::with_friday) : Data{};
    const Data& on_file = leaves_out ? other : data;
    const bool of_days = chart == Chart::days, shows = file == File::shows_its_cut || leaves_out, dates = scene.dates;
    const bool own_months = chart == Chart::own_months, own_weeks = chart == Chart::own_weeks;
    const bool own_rows = own_months || own_weeks, of_weeks = own_rows || chart == Chart::joined_weeks;
    const bool inside = file == File::begins_inside;
    const bool sunday_ends = file == File::all_cut_there || file == File::weeks_cut_there || inside;
    // Hours with a close between two days take a day that is stamped inside them for one that opens late, where its
    // prices show no cut and its stamp no date. With lookahead such a day shows from its stamp on.
    const bool late = file == File::only_stamps && !dates && scene.opens != 17;
    const Stamp filed_from = scene.when.filed_from;
    const auto from_date = [](Stamp date) {
        const auto civil = native_calendar::native_civil_date(date);
        return " from " + std::to_string(civil.month) + '/' + std::to_string(civil.day) + " on";
    };
    const auto name = std::string(scene.hours) + (&scene.when == &spring ? " in spring" : "") + ", cut at midnight "
        + scene.midnight + (inside ? ", data" + from_date(scene.when.first) : "")
        + (filed_from ? " and a file" + from_date(filed_from) : "") + ", a chart of "
        + (chart == Chart::hours ? "hours" : of_days ? "such days" : own_weeks ? "the file's weeks of such days"
            : own_months ? "the file's months of such days" : of_weeks ? "weeks joined from such days"
            : "days joined from hours")
        + (shows ? ", the prices show the cut" : file == File::none ? ", no file beside it"
            : file == File::weeks_and_months ? ", their weeks and months beside it"
            : file == File::months ? ", their months beside it"
            : file == File::second_feed ? ", these days as a second feed"
            : sunday_ends ? ", weeks and months that are cut there beside it" : "")
        + (file == File::all_cut_there ? ", days, too" : "")
        + (file == File::no_short_days ? ", no bar for the evening of a Sunday"
            : file == File::with_friday ? ", a Sunday's evening in the bar of the Friday" : "")
        + (leaves_out && scene.off ? ", a Monday off" : "")
        + (listed ? ", all days listed" : "") + (during ? ", made while it runs" : ", written in the script");
    std::vector<Request> asked;
    // The file ends the days of these hours an hour behind their close.
    if (chart == Chart::joined_days && during && &scene.when == &autumn && !dates && scene.opens == 17
        && (file == File::shows_its_cut || file == File::only_stamps || file == File::all_cut_there))
        asked.push_back({"1D", false});
    for (const char* const timeframe : {"D", "W", "2W", "M", "2M"}) {
        if (std::string(timeframe) == "2M" && !inside) continue;
        const bool day = timeframe[0] == 'D', month = timeframe[0] == 'M';
        // Without such prices a month ends with the hours of its last date. A chart of weeks is asked for two of them
        // and for the months, and one of months for these.
        if (own_months ? !month
            : of_weeks ? day || std::string(timeframe) == "W"
                       : (day && (chart != Chart::hours || !shows || !dates))
                           || (month && !of_days && !sunday_ends && (!shows || !dates))) continue;
        asked.push_back({timeframe, false});
        if (!late) asked.push_back({timeframe, true});
    }
    auto bars = on_file.days;
    if (file == File::only_stamps)
        for (Bar& bar : bars) {
            bar.high = bar.close = bar.close + 0.25;
            bar.volume = 1;
        }
    Script script(scene.when.zone, scene.hours, asked, during);
    const auto beside = [&](const char* timeframe, const std::vector<Bar>& all) {
        return script.set_native_security_feed(timeframe, all.data(), static_cast<int>(all.size()));
    };
    const auto filed = [&] {
        if (file == File::none) return true;
        if (file == File::months) return beside("M", made_of_days(data, "M", false));
        if (file == File::second_feed)
            return script.set_aux_security_feed(data.days.data(), static_cast<int>(data.days.size()), "1D");
        const bool days = file != File::weeks_and_months && file != File::weeks_cut_there && !inside;
        if (days && !beside("D", bars)) return false;
        if (shows || file == File::only_stamps) return true;
        if (sunday_ends) return beside("W", cut_there(data, "W", inside)) && beside("M", cut_there(data, "M", inside));
        return beside("W", made_of_days(data, "W", false)) && beside("M", made_of_days(data, "M", false));
    };
    const auto longer = made_of_days(data, own_months ? "M" : "W", false);
    const auto& rows = own_rows ? longer : of_weeks || of_days ? data.days : data.hours;
    const char* const chart_tf = own_months ? "1M" : of_weeks ? "1W" : chart == Chart::hours ? "60" : "1D";
    if ((!listed || script.set_symbol_calendar(data.list)) && filed())
        script.run(rows.data(), static_cast<int>(rows.size()), own_rows ? chart_tf : of_weeks || of_days ? "1D" : "60",
                   chart_tf);
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto text = [](const Held& of) { return std::to_string(of.first) + '-' + std::to_string(of.second); };
    const auto shown_by = [&](const Bar& bar) { return bar.timestamp ? text(held(bar)) : std::string("nothing"); };
    // The data begin inside any other first bar. On hours without a close between two days a day on file can belong to
    // the date of its stamp. Then two weeks go by the dates, and by these the first ones began before the data. With a
    // night apart from the day the first bar isn't compared, nor is it where the market trades on every date. A file
    // that begins inside begins with the data. But among rows of a day their dates tell in which month these began.
    const auto shows_first = [&](const std::string& timeframe) {
        if (inside) return !of_days;
        if (leaves_out || scene.night_apart() || scene.every_date) return false;
        return !sunday_ends ? timeframe == "W"
            : timeframe == "2W" && file == File::all_cut_there && !of_days && (dates || scene.opens != 17);
    };
    // A day that no listed one holds could stand alone as a whole bar, or what trades ahead of the file. But nothing
    // shows before the first one is over.
    const bool alone = filed_from
        || (of_days ? scene.off || scene.night_apart() : of_weeks && scene.behind_close());
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        auto all = made_of_days(on_file, asked[i].timeframe, sunday_ends);
        const bool first = shows_first(asked[i].timeframe);
        const int begins = filed_from ? 1 : held(all.front()).first;
        if (filed_from && asked[i].timeframe[0] == '2') all.front().open = begins;  // two of the file's bars
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const auto& of_chart = script.rows[at];
            const Bar* found = nullptr;
            for (const Bar& bar : all) {
                // Hours that the file leaves out in front of a bar are the first ones of this bar.
                const bool by_stamp = leaves_out && !dates && chart == Chart::hours;
                const int opens = &bar == &all.front() ? begins
                    : by_stamp ? held(bar).first : held((&bar)[-1]).second + 1;
                if (asked[i].ahead ? opens <= of_chart.first : held(bar).second <= of_chart.second) found = &bar;
            }
            const auto& read = script.reads[at][i];
            const bool in_first = !found || found == &all.front();
            const bool goes_on = leaves_out && in_first && read.now.timestamp
                && held(read.now).second > held(all.front()).second;
            if (!goes_on && (found ? in_first && !first : !alone)) continue;
            // The first bar of all can lack what lies ahead of the data.
            const bool front = !in_first && found > &all[1];
            const auto want = shown_by(found ? *found : Bar{}) + (front ? " behind " + shown_by(found[-1]) : "");
            const auto shown = shown_by(read.now) + (front ? " behind " + shown_by(read.front) : "");
            if (want == shown || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on the chart bar of rows " << text(of_chart)
                      << ": expected " << want << ", got " << shown;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() - 1 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    constexpr Scene scenes[]{{"1700-1700", 17, "UTC", 0, true, autumn},
                             {"1700-1700", 17, "of a place an hour ahead of UTC", -1, false, autumn},
                             {"1700-1700", 17, "of the exchange", 5, true, autumn},
                             {"1700-1700:23456", 17, "of a place an hour ahead of UTC", -1, false, autumn},
                             {"1800-1700", 18, "UTC", 0, true, autumn},
                             {"1800-1700", 18, "of the exchange", 5, true, autumn},
                             {"1700-1700", 17, "UTC", 0, true, spring},
                             {"1700-1700", 17, "of a place two hours ahead of UTC", -2, false, spring},
                             {"1700-1700", 17, "of the exchange in summer", 4, true, spring, 17, 17, 17, false, false,
                              0, true},
                             {"1700-1700", 17, "of the exchange in winter", 5, true, winter, 17, 17, 17, false, false,
                              0, true},
                             {"1800-1700", 18, "of a place an hour ahead of UTC", -1, false, spring},
                             {"1900-0700,0900-1300", 19, "of a place an hour ahead of the exchange", 4, false, autumn,
                              13, 7, 9},
                             {"1900-0700,0900-1300", 19, "of the exchange", 5, true, autumn, 13, 7, 9},
                             {"1900-0700,0900-1300:23456", 19, "of the exchange", 5, true, autumn, 13, 7, 9},
                             {"1900-0700,0900-1300", 19, "of a place thirteen hours ahead of the exchange", -8, false,
                              autumn, 13, 7, 9},
                             {"1500-0500,0900-1400:23456", 15, "of a place twelve hours behind the exchange", 17,
                              false, autumn, 14, 5, 9, true},
                             {"1500-0500,0900-1300:23456", 15, "of a place fourteen hours behind the exchange", 19,
                              false, autumn, 13, 5, 9, true},
                             {"1500-0500,0900-1300", 15, "of a place fourteen hours behind the exchange", 19, false,
                              autumn, 13, 5, 9, true},
                             {"24x7", 24, "of a place an hour ahead of the exchange", 4, false, autumn, 24, 24, 24,
                              false, true},
                             {"1700-1700:23456", 17, "of a place an hour behind the exchange", 6, false, autumn, 17, 17,
                              17, false, false, in_2029(10, 8)},
                             {"1800-1700", 18, "of a place an hour behind the exchange", 6, false, autumn, 17, 17, 17,
                              false, false, in_2029(10, 8)},
                             {"1700-1700", 17, "UTC", 0, true, autumn, 17, 17, 17, false, false, in_2029(10, 8)},
                             {"1700-1700", 17, "of a place an hour ahead of UTC", -1, false, three_days},
                             {"1700-1700", 17, "of a place an hour ahead of UTC", -1, false, a_friday},
                             {"1700-1700", 17, "of a place eleven hours behind UTC", 11, false, last_day},
                             {"1700-1700", 17, "of a place an hour ahead of UTC", -1, false, an_hour_ahead},
                             {"1700-1700", 17, "of a place an hour ahead of UTC", -1, false, two_days_ahead},
                             {"1700-1700:23456", 17, "of a place an hour ahead of UTC", -1, false, to_october},
                             {"1700-1700", 17, "of the exchange in summer", 4, true, november_2031},
                             {"1800-1700", 18, "of the exchange in summer", 4, true, november_2031}};
    bool ok = true;
    for (const Scene& scene : scenes) {
        const auto data = data_of(scene);
        const auto play = [&](Chart chart, File file, bool listed, bool during) {
            ok &= check(data, scene, chart, file, listed, during);
        };
        for (const bool listed : {false, true})
            for (const bool during : {false, true}) {
                if (&scene.when == &to_october) {
                    for (const Chart chart : {Chart::days, Chart::joined_weeks})
                        for (const File file : {File::weeks_and_months, File::months})
                            play(chart, file, listed, during);
                    continue;
                }
                if (&scene.when == &november_2031) {
                    play(Chart::own_months, File::second_feed, listed, during);
                    continue;
                }
                if (scene.when.inside) {
                    for (const Chart chart : {Chart::hours, Chart::joined_days, Chart::days})
                        if (chart != Chart::days || !scene.when.filed_from)
                            play(chart, File::begins_inside, listed, during);
                    continue;
                }
                if (scene.cut < -2) {  // inside the last session of a month
                    for (const File file : {File::weeks_cut_there, File::all_cut_there})
                        play(Chart::days, file, listed, during);
                    continue;
                }
                if (scene.behind_close()) {
                    if (!listed) continue;
                    play(Chart::own_weeks, File::shows_its_cut, listed, during);
                    for (const File file : {File::none, File::weeks_and_months})
                        play(Chart::days, file, listed, during);
                    continue;
                }
                if (scene.night_apart() && !scene.friday_night)
                    for (const File file : {File::shows_its_cut, File::second_feed})
                        play(Chart::own_weeks, file, listed, during);
                if (scene.night_apart() && scene.dates) continue;  // only these weeks, whose stamps name dates here
                if (scene.night_apart() || scene.half_a_year) {
                    for (const Chart chart : {Chart::hours, Chart::joined_days})
                        play(chart, File::shows_its_cut, listed, during);
                    if (scene.half_a_year) continue;
                    for (const File file : {File::shows_its_cut, File::none, File::weeks_and_months})
                        play(Chart::days, file, listed, during);
                    continue;
                }
                if (scene.off && scene.dates) {
                    for (const Chart chart : {Chart::hours, Chart::joined_days})
                        play(chart, File::no_short_days, listed, during);
                    continue;
                }
                if (scene.off) {
                    for (const File file : {File::none, File::weeks_and_months, File::weeks_cut_there})
                        play(Chart::days, file, listed, during);
                    continue;
                }
                if (scene.every_date) {
                    for (const Chart chart : {Chart::hours, Chart::joined_days})
                        for (const File file : {File::weeks_cut_there, File::all_cut_there})
                            if (!listed) play(chart, file, listed, during);
                    continue;
                }
                for (const Chart chart : {Chart::hours, Chart::joined_days})
                    for (const File file : {File::shows_its_cut, File::only_stamps, File::all_cut_there})
                        play(chart, file, listed, during);
                for (const File file : {File::shows_its_cut, File::none, File::weeks_and_months, File::weeks_cut_there,
                                        File::all_cut_there}) play(Chart::days, file, listed, during);
                if (!scene.dates)
                    for (const File file : {File::weeks_and_months, File::months})
                        play(Chart::joined_weeks, file, listed, during);
                // Such days on hours without a close stand in test_listed_days_cut_on_file.cpp.
                if (!scene.dates && scene.opens == 17) continue;
                for (const Chart chart : {Chart::hours, Chart::joined_days})
                    for (const File file : {File::no_short_days, File::with_friday}) play(chart, file, listed, during);
            }
    }
    return ok ? 0 : 1;
}
