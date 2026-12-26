#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// A bar of the exchange's own file is never shown ahead of its end. The run can count its bars of one hour or of four
// from another time than the file: a day opens late, closes late or trades in a break of its hours, and nobody told it,
// or the file is cut at whole hours where the market opens at half past. A bar on file then goes on behind the run's
// own bar in which it opens. It shows with the one in which it ends, and that is late by a part of its length at the
// most. A bar of the run in which none on file ends shows its rows, as where the file lacks one. With the hours of that
// date told each bar on file shows from its very end. So it is for requests in the script's text and for those made
// while it runs, also with lookahead, where a script asks for the bar before the running one, and also on the first day
// of the data. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int step = 5;  // in minutes. A price names the time to which such a step leads

// June 2030, in UTC. The 3rd is a Monday.
constexpr Stamp midnight(int day) { return native_calendar::native_civil_days(2030, 6, day) * 1440 * minute; }

double price(Stamp at) { return static_cast<double>((at - midnight(1)) / (step * minute)); }

// Trading whose bars count from one time on, also over its breaks. In minutes from midnight of `day`.
struct Session {
    int day;
    std::vector<std::pair<int, int>> trades;
    int counted_from;
    bool by_the_clock = false;  // its first bar is stamped at that time, and else with its first trade
    int until = 0;              // up to where the run expects it to go on, if nobody said that it ends sooner
};

struct Scene {
    const char* name;
    const char* hours;
    const char* own_hours;            // of a single day, or null if every day is like that one
    std::vector<Session> other_days;  // each of them
    // The day of its own, as the usual hours count its bars and as the file does. Without the former it is always told.
    std::vector<Session> by_hours, on_file;
    std::vector<int> days{6, 7, 11, 12};
    int own_day = 11;  // a Tuesday behind a day off
};
const std::vector<Scene> scenes{
    {"a day that opens late", "1800-1400", "0830-1400",
     {{0, {{-360, 840}}, -360}}, {{0, {{510, 840}}, -360}}, {{0, {{510, 840}}, 510}}},
    {"a day that opens late and closes early", "1800-1400", "0830-1045",
     {{0, {{-360, 840}}, -360}}, {{0, {{510, 645}}, -360, false, 840}}, {{0, {{510, 645}}, 510}}},
    {"a day whose first hour ends with the run's", "1800-0200U0915-1600", "0915-1600A0900",
     {{0, {{-360, 120}, {555, 960}}, -360}}, {{0, {{555, 960}}, -360}}, {{0, {{555, 960}}, 540}}},
    {"a day that counts anew behind its break", "1800-0200,0915-1200,1300-1600", "0945-1200,1300-1600",
     {{0, {{-360, 120}}, -360}, {0, {{555, 720}}, 555}, {0, {{780, 960}}, 780}},
     {{0, {{585, 720}}, 555}, {0, {{780, 960}}, 780}}, {{0, {{585, 720}}, 585}, {0, {{780, 960}}, 780}}},
    {"a day that trades in its break", "0200-0500,1000-1600", "0200-0500,0815-1600",
     {{0, {{120, 300}}, 120}, {0, {{600, 960}}, 600}},
     {{0, {{120, 300}}, 120}, {0, {{495, 600}}, 120}, {0, {{600, 960}}, 600}},
     {{0, {{120, 300}}, 120}, {0, {{495, 960}}, 495}}},
    {"data that begin with a day that opens late", "1800-1400", "0830-1400",
     {{0, {{-360, 840}}, -360}}, {{0, {{510, 840}}, -360}}, {{0, {{510, 840}}, 510}}, {11, 12}},
    {"a day that opens late and closes late", "1800-1400", "0830-1430",
     {{0, {{-360, 840}}, -360}}, {{0, {{510, 870}}, -360, false, 1080}}, {{0, {{510, 870}}, 510}}},
    {"a Saturday that trades in the break of other days", "0800-1200,1330-1500", "1000-1415",
     {{0, {{480, 720}}, 480}, {0, {{810, 900}}, 810}},
     {{0, {{600, 810}}, 480}, {0, {{810, 855}}, 810, false, 900}}, {{0, {{600, 855}}, 600}}, {6, 7, 8, 11}, 8},
    {"a night counted from the morning of a day off", "1730F-0200U0845-1545", "0845F-1545FU1730F-0200U0845-1545",
     {{0, {{-390, 120}, {525, 945}}, -390}}, {}, {{0, {{-915, -495}, {-390, 120}, {525, 945}}, -915}}},
    {"a file cut at whole hours", "0930-1600", nullptr,
     {}, {{0, {{570, 960}}, 570}}, {{0, {{570, 960}}, 540, true}}},
};
// Each day trades on for ten minutes, and nobody said so. The day's last chart bar holds them, and so the bars on file
// that end in it: requests as long as the chart's bars or shorter show them there and not on the next day.
const Scene closes_behind{"a market that closes behind its hours", "0915-1600", nullptr,
                          {}, {{0, {{555, 970}}, 555}}, {{0, {{555, 970}}, 555}}};

std::vector<Session> sessions(const Scene& scene, bool as_on_file) {
    std::vector<Session> all;
    for (const int day : scene.days)
        for (Session one : scene.own_hours && day != scene.own_day ? scene.other_days
                                                                   : as_on_file ? scene.on_file : scene.by_hours) {
            one.day = day;
            all.push_back(one);
        }
    return all;
}

// The bars of so many minutes. Those of the run have the rows that lie in them for their volume, and each row lasts
// `width` minutes. Those on file have half a one, which tells them from the others. `over`: when each of them is over,
// by the count or with the market. A day can close sooner without a word to the run. Then only the next row tells it.
std::vector<Bar> bars_of(const std::vector<Session>& sessions, int length, int width,
                         std::vector<double>* over = nullptr) {
    std::vector<Bar> bars;
    for (const Session& session : sessions) {
        const int closes_by_hours = session.until ? session.until : session.trades.back().second;
        int cell = -1;
        for (const auto& [opens, closes] : session.trades)
            for (int at = opens; at < closes; at += step) {
                const auto time = midnight(session.day) + at * minute;
                const int its = (at - session.counted_from) / length;
                if (its != cell) {
                    const int counted = session.counted_from + its * length;
                    const bool with_a_trade = cell < 0 && !session.by_the_clock;
                    bars.push_back({price(time), 0, price(time), 0, 0,
                                    with_a_trade ? time : midnight(session.day) + counted * minute});
                    const int ends = std::min(counted + length, closes_by_hours);
                    if (over) over->push_back(price(midnight(session.day) + ends * minute));
                }
                cell = its;
                bars.back().high = bars.back().close = price(time + step * minute);
                bars.back().volume += step;
            }
    }
    for (Bar& bar : bars) bar.volume = width ? bar.volume / width : 0.5;
    return bars;
}

// What each of the run's own bars of the requested length shows: the last bar on file that ends in it, or its rows.
std::vector<Bar> shown_by(const std::vector<Bar>& own, const std::vector<Bar>& file) {
    auto shown = own;
    std::size_t next = 0;
    for (std::size_t at = 0; at < own.size(); ++at)
        for (; next < file.size() && file[next].close <= own[at].close; ++next) shown[at] = file[next];
    return shown;
}

// The bars that a request has read: with lookahead each when it opens, and else when it is whole.
struct Read {
    Bar newest{}, before{};
    void take(const Bar& bar, bool whole, bool ahead) {
        if (!ahead && !whole) return;
        if (bar.timestamp != newest.timestamp) before = newest;
        newest = bar;
    }
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    const bool ahead;
    Read read;
    Made(source::PineRuntimeSecurityCursor made, bool ahead) : cursor(std::move(made)), ahead(ahead) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool whole) { read.take(bar, whole, ahead); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Bar> shown;  // on each chart bar. With lookahead the bar before the running one

    Reader(const Scene& scene, bool told, std::string timeframe, bool runs, bool ahead)
        : timeframe_(std::move(timeframe)), runs_(runs), ahead_(ahead) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        if (scene.own_hours && !add_session_holiday(20300610)) throw std::runtime_error("the day off");
        if (told && !add_session_correction(20300600 + scene.own_day, scene.own_hours))
            throw std::runtime_error("the hours");
        configure_pine_strategy(source::PineStrategyConfig{});
        if (runs_) runtime_contexts().enable_history();
    }

private:
    const std::string timeframe_;
    const bool runs_, ahead_;
    Read read_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!runs_) register_security_eval(0, timeframe_, input_tf_, ahead_, false);
    }
    void evaluate_security(int, const Bar& bar, bool whole) override { read_.take(bar, whole, ahead_); }
    void on_source_bar(const Bar&) override {
        if (runs_) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({0, timeframe_, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe_, ahead_, false, false), ahead_);
            });
            service.advance(handle, runtime_security_frontier());
            read_ = dynamic_cast<const Made&>(service.published(handle)).read;
        }
        shown.push_back(ahead_ ? read_.before : read_.newest);
    }
};

std::string clock(double price) {
    const auto since = static_cast<Stamp>(price) * step;
    const auto two = [](Stamp number) { return (number < 10 ? "0" : "") + std::to_string(number); };
    return "June " + std::to_string(1 + since / 1440) + ", " + two(since % 1440 / 60) + ':' + two(since % 60);
}

std::string words(const Bar& bar) {
    if (!bar.timestamp) return "none";
    return "the one from " + clock(bar.open) + " to " + clock(bar.close) + (bar.volume < 1 ? " on file" : " of rows");
}

struct Case {
    bool told;
    int width, chart, length;  // of the rows, of the chart's bars and of the requested ones, in minutes
    bool runs, ahead;
};

bool waits_for_each_end(const Scene& scene, const Case& one) {
    const auto name = std::string(scene.name) + (!scene.own_hours ? "" : one.told ? ", told" : ", untold")
        + " | rows of " + std::to_string(one.width) + ", chart of " + std::to_string(one.chart) + ", "
        + std::to_string(one.length) + (one.runs ? " requested while it runs" : " requested in the script's text")
        + (one.ahead ? ", the bar before with lookahead" : "");
    const auto counted = sessions(scene, one.told);
    std::vector<double> bar_over, own_over;  // when the chart's bars and the run's own ones of the requested length are
    const auto rows = bars_of(counted, one.width, one.width),
               bars = bars_of(counted, one.chart, one.width, &bar_over),
               own = bars_of(counted, one.length, one.width, &own_over);
    auto file = bars_of(sessions(scene, true), one.length, 0);
    if (file.front().timestamp < rows.front().timestamp) file.erase(file.begin());  // the data begin with the first row
    const auto shown = shown_by(own, file);
    Reader reader(scene, one.told, std::to_string(one.length), one.runs, one.ahead);
    if (!reader.set_native_security_feed(std::to_string(one.length), file.data(), static_cast<int>(file.size()))) {
        std::cerr << "NOT COMPARED " << name << ": the file isn't taken: " << reader.last_error() << '\n';
        return false;
    }
    reader.run(rows.data(), static_cast<int>(rows.size()), std::to_string(one.width), std::to_string(one.chart));
    if (!reader.last_error().empty() || reader.shown.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": " << reader.shown.size() << " chart bars of " << bars.size() << ' '
                  << reader.last_error() << '\n';
        return false;
    }
    // A request in the script's text that is shorter than the chart's bars reads the file alone.
    const bool by_file = !one.runs && one.length < one.chart;
    int wrong = 0;
    for (std::size_t at = 0, over = 0, filed = 0; at < bars.size(); ++at) {
        // The bars that are over with this chart bar. With lookahead those before the one that holds its opening.
        while (over < own.size() && (one.ahead ? own[over].open <= bars[at].open : own_over[over] <= bar_over[at]))
            ++over;
        while (filed < file.size() && file[filed].close <= bars[at].close) ++filed;
        const auto many = one.ahead && over ? over - 1 : over;
        const Bar want = by_file ? (filed ? file[filed - 1] : Bar{}) : many ? shown[many - 1] : Bar{};
        const Bar& got = reader.shown[at];
        const bool same = got.open == want.open && got.high == want.high && got.low == want.low
            && got.close == want.close && got.volume == want.volume;
        if (same || wrong++) continue;
        std::cerr << "FAIL " << name << ": the chart bar that ends " << clock(bars[at].close) << " shows " << words(got)
                  << ", expected " << words(want) << '\n';
    }
    if (wrong > 1) std::cerr << "     and " << wrong - 1 << " chart bars more\n";
    return !wrong;
}
}  // namespace

int main() {
    int cases = 0, wrong = 0;
    const auto play = [&](const Scene& scene, const Case& one) {
        ++cases;
        try {
            if (!waits_for_each_end(scene, one)) ++wrong;
        } catch (const std::exception& error) {
            std::cerr << "NOT COMPARED " << scene.name << ": " << error.what() << '\n';
            ++wrong;
        }
    };
    constexpr std::pair<int, int> charts[]{{5, 5}, {15, 15}, {5, 60}, {5, 240}};  // the rows and the chart's bars
    for (const auto& scene : scenes)
        for (const bool told : {false, true})
            for (const auto& [width, chart] : charts)
                for (const int length : {60, 240})
                    for (const bool runs : {false, true}) {
                        if (told ? !scene.own_hours : scene.by_hours.empty()) continue;
                        play(scene, {told, width, chart, length, runs, false});
                        if (length > chart) play(scene, {told, width, chart, length, runs, true});
                    }
    constexpr std::pair<int, int> within[]{{60, 30}, {60, 60}, {240, 30}, {240, 60}, {240, 120}, {240, 240}};
    for (const auto& [chart, length] : within)
        for (const bool runs : {false, true}) play(closes_behind, {false, step, chart, length, runs, false});
    std::cout << cases << " runs, " << wrong << " wrong\n";
    return wrong ? EXIT_FAILURE : EXIT_SUCCESS;
}
