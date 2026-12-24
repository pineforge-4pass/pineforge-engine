#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days at the midnight of another place. No later stamp says where its last bar ends: "The last one
// on file ends at the next such midnight, or with the last hours before it" (docs/pages/mtf.md). The run ends with that
// bar here. So with lookahead the running day, week or two weeks have all of their hours on each chart bar in them, and
// without it they are over on the last chart bar, not before. The hour at which the file cuts its days can move, as
// where the exchange and that place change their clocks in different weeks: between the opening of the market and an
// hour behind it, or between its close and an hour ahead of that. An hour behind the opening each Sunday has a short
// day, and a week is stamped on the evening of the Saturday. In a quiet market the first hour of the last day can stand
// at the day's own close already, and that day isn't over then. Nor is it where a file has the volume of an hour for
// each of its bars. And the data can go on into a Saturday that trades, of which nobody has told the run. The last bar
// on file isn't over with the Friday then, though the hours are. So close[1] is always the close of the day, the week
// or the two weeks before.
//
// An exchange can have closes of its own, as from an auction, and a file no volumes. The high and the low of the last
// bar show then that it is made of the hours up to the end. "Some files leave the short day of a Sunday out. Then the
// evening belongs to Monday's bar, and Friday's ends on Friday" (the same page), and there, too, these two prices tell
// it. The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number, but for
// the last one in that quiet market. A close of the exchange's own lies a quarter above the last hour's.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr const char* zone = "Etc/GMT+5";
constexpr Stamp first_monday = native_calendar::native_civil_days(2029, 1, 1);
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 5, 7);  // a Monday
constexpr Stamp moves = native_calendar::native_civil_days(2029, 6, 4);       // a Monday
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 6, 29);  // the Friday of a second week
static_assert((first_date - first_monday) % 14 == 0 && (last_date - first_monday) % 14 == 11);

// `closes`: when the session of a date does. It opens at 17:00 on the evening before.
// `first`, `then`: the hour of each date at which the file cuts its days, before `moves` and from then on.
// `returns`: whether the last hour trades at the price of the first one of the last day on file.
// `one_volume`: whether each bar on file has the volume of an hour.
// `saturday`: whether the data go on into a Saturday that trades, up to the file's cut. Nobody has told the run of it.
// `own_closes`: whether the file has closes of the exchange's own, and no volumes.
// `no_sundays`: whether the file leaves out the short days of the Sundays.
struct Scene {
    const char* hours;
    int closes, first, then;
    bool returns = false, one_volume = false, saturday = false, own_closes = false, no_sundays = false;
};

// A bar of the file with the numbers of its first and of its last hour. A Monday's begins with the evening before, also
// where the file leaves out the first hours of that. A chart of days shows it with that evening then. On one of hours
// it shows with lookahead `from` the hour of its stamp on, or from the evening on if that is a midnight by UTC and so
// can be a date.
struct Filed {
    Bar bar;
    Stamp date;  // on which it begins to trade
    int first, last, from;
};
struct Data {
    std::vector<Bar> hours;
    std::vector<Filed> days;
    SessionDates list;
};
void add_to(Filed& filed, const Bar& bar, int last) {
    filed.bar.high = std::max(filed.bar.high, bar.high);
    filed.bar.low = std::min(filed.bar.low, bar.low);
    filed.bar.close = bar.close;
    filed.bar.volume += bar.volume;
    filed.last = last;
}
Data data_of(const Scene& scene) {
    Data out;
    const auto midnight = [](Stamp date) { return (date * 24 + 5) * hour; };
    const auto cut_of = [&](Stamp date) { return midnight(date) + (date < moves ? scene.first : scene.then) * hour; };
    for (Stamp date = first_date; date <= last_date + scene.saturday; ++date) {
        const bool made_up_for = date > last_date;
        if ((date - first_monday) % 7 > 4 && !made_up_for) continue;
        const Stamp from = midnight(date) - 7 * hour;
        const Stamp until = midnight(date) + (made_up_for ? scene.then : scene.closes) * hour;
        out.list.emplace_back(from, until);
        int left_out = 0;  // the first hour of this date that the file leaves out
        for (Stamp at = from; at < until; at += hour) {
            const int number = static_cast<int>(out.hours.size()) + 1;
            const bool last = date == last_date && at + hour == until;
            const double price = last && scene.returns ? out.days.back().bar.open : number;
            const Bar row{price, price, price, price, 1, at};
            out.hours.push_back(row);
            const Stamp on = (at - 5 * hour) / day_ms;
            const Stamp cut = cut_of(on) <= at ? cut_of(on) : cut_of(on - 1);
            if (!out.days.empty() && out.days.back().bar.timestamp == cut) {
                add_to(out.days.back(), row, number);
                continue;
            }
            if (scene.no_sundays && cut < from) {  // so early is a Monday's evening alone, behind the weekend
                if (!left_out) left_out = number;
                continue;
            }
            const int first = left_out ? left_out : number;
            out.days.push_back({row, date, first, number, cut % day_ms == 0 ? first : number});
            out.days.back().bar.timestamp = cut;
            left_out = 0;
        }
    }
    return out;
}

// The bars that these days make. Each has the stamp of its first day, and a day counts for the date on which it begins
// to trade. Two weeks count from the year's first Monday.
std::vector<Filed> made_of_days(const Data& data, const std::string& timeframe) {
    if (timeframe == "D") return data.days;
    std::vector<Filed> out;
    const Stamp length = timeframe == "W" ? 7 : 14;
    for (const Filed& day : data.days) {
        const auto period_of = [&](const Filed& one) { return (one.date - first_monday) / length; };
        if (!out.empty() && period_of(out.back()) == period_of(day)) add_to(out.back(), day.bar, day.last);
        else out.push_back(day);
    }
    return out;
}

struct Request {
    std::string timeframe;
    bool ahead;  // with lookahead
};

// A requested bar and close[1] beside it, the close of the bar before.
struct Value {
    Bar bar{};
    double before = 0;

    void take(const Bar& next) {
        if (next.timestamp != bar.timestamp) before = bar.close;
        bar = next;
    }
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Value>> reads;
    std::vector<Bar> bars;  // of the chart

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Value value;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value.take(bar);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* hours, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), now_(requests.size()) {
        set_syminfo_type("futures");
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
        if (complete || asked[place].ahead) now_[place].take(bar);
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
        bars.push_back(bar);
    }

    std::vector<Value> now_;
};

// `of_days`: a chart of the days that the run joins from these hours, else one of the hours.
bool check(const Data& data, const Scene& scene, bool of_days, bool weeks, bool listed, bool during) {
    const auto name = std::string(scene.hours) + ", cut at " + std::to_string(scene.first) + ":00, later at "
        + std::to_string(scene.then) + ":00" + (scene.returns ? ", back at the first price at the end" : "")
        + (scene.one_volume ? ", one volume for every bar on file" : "")
        + (scene.saturday ? ", up to a Saturday that nobody told" : "")
        + (scene.own_closes ? ", closes of its own and no volumes" : "")
        + (scene.no_sundays ? ", no short days on Sundays" : "") + ", a chart of "
        + (of_days ? "days" : "hours") + (weeks ? ", weeks on file, too" : "")
        + (listed ? ", all days listed" : "") + (during ? ", made while it runs" : ", written in the script");
    std::vector<Request> asked;
    for (const char* const timeframe : {"D", "W", "2W"}) {
        // A chart of days has its own days. On hours without a close between two of them a date has an end of its own.
        if (timeframe[0] == 'D' && (scene.closes == 17 || of_days)) continue;
        for (const bool ahead : {false, true}) asked.push_back({timeframe, ahead});
    }
    Script script(scene.hours, asked, during);
    const auto beside = [&](const char* timeframe) {
        std::vector<Bar> bars;
        for (const Filed& filed : made_of_days(data, timeframe)) bars.push_back(filed.bar);
        for (Bar& bar : bars) {
            if (scene.one_volume) bar.volume = 1;
            if (!scene.own_closes) continue;
            bar.close += 0.25;
            bar.high = std::max(bar.high, bar.close);
            bar.volume = 0;
        }
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    if ((!listed || script.set_symbol_calendar(data.list)) && beside("D") && (!weeks || beside("W")))
        script.run(data.hours.data(), static_cast<int>(data.hours.size()), "60", of_days ? "1D" : "60");
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto text = [](const Bar& bar, double before) {
        const auto whole = [](double price) { return std::to_string(static_cast<int>(price)); };
        return "from " + whole(bar.open) + " to " + whole(bar.close) + ", at most " + whole(bar.high)
            + ", the close before " + whole(before);
    };
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto all = made_of_days(data, asked[i].timeframe);
        std::size_t wrong = 0;
        for (std::size_t at = 0; at < script.reads.size(); ++at) {
            const Bar& of_chart = script.bars[at];
            const int first = of_days ? static_cast<int>(of_chart.open) : static_cast<int>(at) + 1;
            const int last = of_days ? static_cast<int>(of_chart.close) : first;
            const Filed* found = nullptr;
            for (const Filed& filed : all)
                if (asked[i].ahead ? (of_days ? filed.first : filed.from) <= first : filed.last <= last) found = &filed;
            if (!found || found - all.data() < 2) continue;  // the data begin inside the first one
            const Value& got = script.reads[at][i];
            const auto want = text(found->bar, found[-1].bar.close), shown = text(got.bar, got.before);
            if (want == shown || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on the chart bar of the hours " << first << '-'
                      << last << ": expected " << want << ", got " << shown;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    constexpr Scene scenes[]{{"1700-1600", 16, 18, 17}, {"1700-1600", 16, 17, 18}, {"1700-1600", 16, 15, 16},
                             {"1700-1700", 17, 18, 17}, {"1700-1700", 17, 17, 18}, {"1700-1700", 17, 18, 18},
                             {"1700-1600", 16, 18, 17, true}, {"1700-1600", 16, 18, 17, false, true},
                             {"1700-1600", 16, 15, 15, false, false, true},
                             {"1700-1700", 17, 16, 16, false, false, true},
                             {"1700-1600", 16, 17, 18, false, false, false, true},
                             {"1700-1600", 16, 18, 17, false, false, false, true},
                             {"1700-1600", 16, 18, 18, false, false, false, true, true},
                             {"1700-1700", 17, 19, 19, false, false, false, true, true}};
    bool ok = true;
    for (const Scene& scene : scenes) {
        const auto data = data_of(scene);
        for (const bool of_days : {false, true}) {
            if (of_days && scene.returns) continue;  // its bars are found by their prices
            for (const bool weeks : {false, true})
                for (const bool listed : {false, true}) {
                    // A week on file lasts to its next stamp, also where the file has no Sundays.
                    if ((scene.saturday && (weeks || listed)) || (scene.no_sundays && weeks)) continue;
                    for (const bool during : {false, true}) ok &= check(data, scene, of_days, weeks, listed, during);
                }
        }
    }
    return ok ? 0 : 1;
}
