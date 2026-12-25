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

// "Where your list names an evening as a day of its own and the file has one bar for it and the day behind it, that bar
// lasts up to its last price, too" (docs/pages/mtf.md). So without lookahead a requested day shows with the chart bar
// that holds the last price of such a bar, and never at the end of the evening. A week and a month without bars of
// their own have it "for the date that holds its stamp" (the same page), here the evening's. A week or a month on file
// can begin with the evening as well, and the one before is over ahead of it then. With lookahead a chart bar shows the
// bar that holds its first price. That is so for a request in the script's text, also for one that has no other beside
// it, and for one that the script makes while it runs, on charts of minutes and in the request's own timeframe.
//
// The same page says how the run's bars show it: the bar on file has "their volume, high and low", while it "can close
// at a price of its own", and "in doubt a bar that begins with such an evening waits for the day behind it: it ends
// with the evening only if its volume or its prices show that it has no more, or if an evening before has a bar of its
// own on file". So a file with other volumes shows no price ahead of its time either, whether the later day has the
// bar's highest price or the closing auction does. And "if your data end inside such a bar, it isn't over yet": then
// the last chart bar still shows the one before, whether the file goes on or ends there. A file that has the evening
// alone and no bar for the day behind it ends that bar with the evening, and one that ends a day ahead of the run keeps
// its last bar. The dates and the prices are made up: each row trades at its number, from 1 on.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day_ms = 1440 * minute;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp last_date = native_calendar::native_civil_days(2029, 3, 30);  // a Friday
// These two dates trade from 18:00 to 20:00 alone: a Friday, and a Wednesday with which a month ends.
constexpr Stamp evenings[]{native_calendar::native_civil_days(2029, 1, 26),
                           native_calendar::native_civil_days(2029, 1, 31)};
constexpr bool in_the_evening(Stamp date) { return date == evenings[0] || date == evenings[1]; }
// The rows of these evenings and of the days behind them. The day before the first one has the rows 235 to 247.
constexpr int friday = 248, friday_ends = 251, monday_ends = 264, wednesday = 278, wednesday_ends = 281;

struct Row {
    Stamp own, filed;  // its own date, and the date of its day on file: an evening counts for the next one there
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Row> dates;
    SessionDates list;
};
Data all_data() {
    Data out;
    for (Stamp date = first_date; date <= last_date; ++date) {
        const auto weekday = (date - first_date) % 7;
        if (weekday > 4) continue;
        const bool evening = in_the_evening(date);
        const int opens = evening ? 1080 : 570, closes = evening ? 1200 : 960;
        const auto next = date + (weekday == 4 ? 3 : 1);
        for (int at = opens; at < closes; at += 30) {
            const auto number = static_cast<double>(out.rows.size() + 1);
            out.rows.push_back({number, number + 0.5, number - 0.5, number, 1, date * day_ms + at * minute});
            out.dates.push_back({date, evening ? next : date});
        }
        out.list.emplace_back(date * day_ms + opens * minute, date * day_ms + closes * minute);
    }
    return out;
}

// How the bars on file stand to their rows, which have a volume of 1 each and a high 0.5 above their price.
struct Prices {
    const char* name;
    double volume;       // of a row on file
    double close;        // how far a bar closes above its last row, as at an auction
    double high = 0;     // how far its high lies above that of its rows
    bool alike = false;  // whether all rows have one high and one low
};
constexpr Prices same{"", 1, 0.75};
constexpr Prices others{", other volumes", 1.3, 0.25};
constexpr Prices at_the_top{", other volumes, closes at the highest price", 1.3, 0.75};
constexpr Prices one_high{", other volumes, one high", 1.3, 0, 0, true};
constexpr Prices another_source{", other volumes, other highs", 1.3, 0.25, 0.25};

// What the file has, and where the run's data end.
struct Scene {
    const char* name = "";
    int last_bar = 0;     // the last bar on file is the last one that begins up to this row; the file has all for 0
    bool lacks = false;   // whether a day behind an evening has no bar on file
    int rows = 0;         // how many rows the run has; all for 0
    bool so_far = false;  // whether the last bar on file has these rows alone
    bool parted = false;  // whether an evening and the day behind it have a bar each
};

// Which day, week or month holds a date.
Stamp period(char unit, Stamp date) {
    if (unit == 'D') return date;
    return unit == 'W' ? (date - first_date) / 7 : native_calendar::native_civil_date(date).month;
}

// The numbers of the first and the last row of a bar.
using Held = std::pair<int, int>;
// The bars that rows make which have the same `key`, one behind the other.
template<class Key>
std::vector<Held> joined(int from, int count, const Key& key) {
    std::vector<Held> out;
    for (int row = from; row <= count; ++row) {
        if (out.empty() || key(row) != key(row - 1)) out.emplace_back(row, row);
        else out.back().second = row;
    }
    return out;
}

// The exchange's bars.
std::vector<Held> on_file(const Data& data, char file, const Scene& scene) {
    auto bars = joined(1, static_cast<int>(data.rows.size()), [&](int row) {
        const Row& date = data.dates[static_cast<std::size_t>(row) - 1];
        return period(file, scene.parted ? date.own : date.filed);
    });
    while (scene.last_bar && bars.back().first > scene.last_bar) bars.pop_back();
    for (auto& [first, last] : bars)
        if (scene.lacks && (first == friday || first == wednesday)) last = first + friday_ends - friday;
    return bars;
}

// The bars that a request of `unit` shows beside such a file. `itself`: it is the chart's own timeframe, and the file
// has others.
std::vector<Held> requested(const Data& data, char file, char unit, const Scene& scene, bool itself) {
    const int count = static_cast<int>(data.rows.size());
    const auto own = [&](int row) { return period(unit, data.dates[static_cast<std::size_t>(row) - 1].own); };
    if (itself) return joined(1, count, own);
    auto bars = on_file(data, file, scene);
    if (file == unit) {
        // Behind the file the run's own rows make the bars.
        const auto behind = joined(bars.back().second + 1, count, own);
        bars.insert(bars.end(), behind.begin(), behind.end());
        return bars;
    }
    std::vector<Held> longer;
    for (const Held& bar : bars) {
        if (longer.empty() || own(longer.back().first) != own(bar.first)) longer.push_back(bar);
        else longer.back().second = bar.second;
    }
    return longer;
}

std::string text(int first, int last) { return std::to_string(first) + '-' + std::to_string(last); }
std::string shown(const Bar& bar) {
    return bar.open > 0 ? text(static_cast<int>(bar.open), static_cast<int>(bar.close)) : "nothing";
}

struct Request {
    char unit;
    bool ahead;  // with lookahead
};
// What it shows on a chart bar with these rows. The bar with which the file ends can have no later row than `newest`.
std::string expected(const std::vector<Held>& bars, bool ahead, int first, int last, int newest) {
    const Held* found = nullptr;
    for (const Held& bar : bars)
        if (ahead ? bar.first <= first : bar.second <= last) found = &bar;
    return found ? text(found->first, std::min(found->second, newest)) : "nothing";
}

enum class Way {
    written,  // the requests stand in the script's text
    plain,    // so, and none of them has lookahead
    made      // the script makes them while it runs
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;
    std::vector<std::vector<Bar>> reads;
    std::vector<Held> rows;  // of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const std::vector<Request>& requests, Way way)
        : asked(requests), during(way == Way::made), now_(requests.size()) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        if (way != Way::plain) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), std::string(1, asked[i].unit), input_tf_, asked[i].ahead,
                                   false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            auto& service = runtime_contexts();
            const std::string timeframe(1, asked[i].unit);
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.emplace_back(static_cast<int>(bar.open), static_cast<int>(bar.close));
    }

    std::vector<Bar> now_;
};

bool check(const Data& data, char file, const std::string& chart, Way way, const Prices& prices, const Scene& scene) {
    const auto name = std::string("the exchange's \"") + file + '"' + scene.name + prices.name + ", chart " + chart
        + (way == Way::made ? ", made while it runs" : way == Way::plain ? ", plain" : ", written in the script");
    auto rows = data.rows;
    if (scene.rows) rows.resize(static_cast<std::size_t>(scene.rows));
    for (std::size_t i = 0; prices.alike && i < rows.size(); ++i) {
        rows[i].high = 1000;
        rows[i].low = 0.5;
    }
    const int newest = scene.so_far ? scene.rows : static_cast<int>(data.rows.size());
    const auto filed = on_file(data, file, scene);
    std::vector<Request> asked;
    for (const char unit : {'D', 'W', 'M'}) {
        // Where the file lacks bars, only those that it has are asked for.
        if (unit != file && (file != 'D' || scene.last_bar || scene.lacks)) continue;
        asked.push_back({unit, false});
        // With lookahead a request would show a bar there that nobody has.
        const bool has_all = !scene.lacks && (!scene.rows || (unit == file && filed.back().second >= scene.rows));
        if (way != Way::plain && has_all) asked.push_back({unit, true});
    }
    std::vector<Bar> bars;
    for (auto [first, last] : filed) {
        if (first > newest) break;
        last = std::min(last, newest);
        const double close = last + prices.close;
        bars.push_back({static_cast<double>(first), prices.alike ? 1000 : std::max(last + 0.5 + prices.high, close),
                        prices.alike ? 0.5 : first - 0.5, close, (last - first + 1) * prices.volume,
                        data.rows[static_cast<std::size_t>(first) - 1].timestamp});
    }
    Script script(asked, way);
    if (script.set_symbol_calendar(data.list)
        && script.set_native_security_feed(std::string(1, file), bars.data(), static_cast<int>(bars.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "30", chart);
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const bool itself = asked[i].unit != file && chart == std::string("1") + asked[i].unit;
        const auto all = requested(data, file, asked[i].unit, scene, itself);
        std::size_t wrong = 0, compared = 0;
        for (std::size_t at = 0; at < script.reads.size(); ++at) {
            const auto [first, last] = script.rows[at];
            // Nothing tells whether the bar goes on with which both the data and the file end, or what a request
            // shows for a day that the file lacks.
            if (!scene.rows && at + 1 == script.reads.size()) continue;
            if (scene.lacks && !scene.last_bar && last >= monday_ends) break;
            ++compared;
            const auto want = expected(all, asked[i].ahead, first, last, newest), got = shown(script.reads[at][i]);
            if (want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].unit << '"' << (asked[i].ahead ? " with lookahead" : "")
                      << " on the chart bar of rows " << first << '-' << last << ": expected " << want << ", got "
                      << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << compared << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    const auto data = all_data();
    bool ok = true;
    for (const Way way : {Way::written, Way::plain, Way::made})
        for (const char file : {'D', 'W', 'M'}) {
            const auto play = [&](const char* chart, const Prices& prices, const Scene& scene) {
                ok &= check(data, file, chart, way, prices, scene);
            };
            const bool days = file == 'D';
            for (const char* const chart : {"30", "240", "1D", file == 'M' ? "1M" : "1W"})
                for (const Prices& prices : {same, others, at_the_top, one_high}) play(chart, prices, {});
            for (const Prices& prices : {same, others, at_the_top}) {
                play("30", prices, {" up to such a bar", wednesday});
                if (days) play("30", prices, {" up to an evening alone", friday, true});
            }
            for (const char* const chart : {"30", "1D"}) {
                if (!days && chart[0] == '1') continue;
                // The data end with an evening or five rows behind it.
                for (const int ends : {friday_ends, friday_ends + 5, wednesday_ends, wednesday_ends + 5}) {
                    const bool late = ends >= wednesday;
                    if (!days && late != (file == 'M')) continue;
                    for (const Prices& prices : {same, others, at_the_top}) {
                        play(chart, prices, {", data end", 0, false, ends});
                        play(chart, prices, {" up to such a bar, data end", late ? wednesday : friday, false, ends});
                        // By its volume a bar of the evening so far is the evening's alone.
                        if (prices.volume != 1 || (ends != friday_ends && ends != wednesday_ends))
                            play(chart, prices, {", data and file end", 0, false, ends, true});
                    }
                }
                for (const Prices& prices : {same, others, at_the_top})
                    if (days) play(chart, prices, {" without the day behind an evening", 0, true});
            }
            if (!days) continue;
            play("30", another_source, {" up to the day before", friday - 1, false, friday_ends - 1});
            for (const Prices& prices : {same, others, at_the_top}) {
                play("30", prices, {" with bars for evenings", 0, false, 0, false, true});
                play("30", prices, {" with bars for evenings, both end", 0, false, wednesday_ends, true, true});
            }
        }
    return ok ? 0 : 1;
}
