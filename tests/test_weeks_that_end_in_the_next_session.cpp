#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Weeks and months on file can be cut some hours behind the opening of their first session, such as at 00:00 UTC
// beside 1700-1700 ... each week or month comes with the day in which it ends" (docs/pages/mtf.md). A file whose
// stamps only write the date of a week's first day has the same stamps. Its weeks open with their first days, and each
// shows with its last one, also where the exchange has a close of its own or where all prices are those of another
// place. Where the file ends ahead of the chart, what is left of the last week or month is a bar of the chart's own
// days, and so is each later one. "A chart of weeks or months that the run makes of days leaves such a file of its
// own timeframe out, and a request for it shows the chart bar itself" (the same page), and nothing of the file comes
// in, also for a week without a row. The next run of the same script reads the file again. "On a chart of hours the
// prices of the rows show it: such a bar closes at the last price ahead of the next stamp, and the next bar opens with
// the row there" (the same page), also in a file of two months. The dates and the prices are made up: the hours count
// from 1 on, and each trades at its number. Only the bars on file have a volume of 5000. Two dates are off, and nobody
// tells it: a Monday, and the first day of a month.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp days_off[]{native_calendar::native_civil_days(2029, 1, 22),
                           native_calendar::native_civil_days(2029, 3, 1)};

struct Scene {
    const char *hours, *type;
    int opens, closes;    // in hours from the midnight of a day's own date, five hours behind UTC
    bool every_day;       // else the days are the weekdays
    int cut;              // the hour in UTC at which the file cuts its bars, or which its stamps write
    bool only_dates;      // whether each bar has the days of its own week or month, else what trades between two cuts
    double official = 0;  // so much above the last price each bar on file closes
    double above = 0;     // so much above the chart's all prices on file lie
};
constexpr Scene scenes[]{
    {"1700-1700", "forex", -7, 17, false, 0, false},
    {"1700-1700", "forex", -7, 17, false, 5, false, 0.25},
    {"1800-1700", "futures", -6, 17, false, 0, false, 0.25},
    {"1800-1700", "futures", -6, 17, false, 5, false},
    {"1700-1700", "forex", -7, 17, false, 0, true},
    {"1700-1700", "forex", -7, 17, false, 5, true, 0.25},
    {"1700-1700", "forex", -7, 17, false, 0, true, 0.25, 0.5},
    {"1800-1700", "futures", -6, 17, false, 0, true, 0.25},
    {"1800-1700", "futures", -6, 17, false, 5, true},
    {"1800-1700", "futures", -6, 17, false, 5, true, 0.25, 10000},
    {"24x7", "crypto", 0, 24, true, 8, false},
};
// `alone`: written in the script, without lookahead and with nothing else that is asked.
enum class Asked { written, made, alone };
// The rows are days at their openings or at their dates, 0:00 UTC. Hours can lie beside them for the requests. Or the
// days are cut where the file is, with a short one on Sundays, or those of the third week are missing. `again`: the
// same script has run on a chart of the file's own timeframe before. `hours`: they are hours, of some two months.
enum class Rows { openings, dates, beside_hours, cut, gap, again, hours };

// Which week or month holds a date.
constexpr Stamp period(char unit, Stamp date) {
    return unit == 'W' ? (date - first_date + 7) / 7 : native_calendar::native_civil_date(date).month % 12;
}
// The first and the last hour of a bar.
struct Held {
    int first, last;
    bool on_file;
};
struct Data {
    std::vector<Bar> hours, days, file;
    std::vector<Stamp> dates;      // of the days
    std::vector<Held> held, bars;  // the hours of the days, and the bars on file and behind it
    std::vector<std::pair<Stamp, Stamp>> list;
};
Data data_of(const Scene& scene, char unit, bool ends_early, int dates) {
    Data out;
    int number = 0;
    Stamp before = -1;
    for (Stamp date = first_date; date < first_date + dates; ++date) {
        if (!scene.every_day && ((date - first_date) % 7 > 4 || date == days_off[0] || date == days_off[1])) continue;
        const Stamp midnight = date * day_ms + 5 * hour;
        const Stamp opens = midnight + scene.opens * hour, closes = midnight + scene.closes * hour;
        const int first = number + 1;
        for (Stamp at = opens; at < closes; at += hour) {
            const double price = ++number, on_file = price + scene.above;
            out.hours.push_back({price, price, price, price, 1, at});
            const Stamp from = scene.only_dates ? date : (at - scene.cut * hour) / day_ms;
            if (const Stamp its = period(unit, from); out.file.empty() || its != before) {
                const Stamp begins = unit == 'W' ? from - (from - first_date + 7) % 7
                                                 : from - native_calendar::native_civil_date(from).day + 1;
                out.file.push_back({on_file, on_file, on_file, on_file, 5000, begins * day_ms + scene.cut * hour});
                out.bars.push_back({number, number, true});
                before = its;
            }
            out.file.back().high = out.file.back().close = on_file + scene.official;
            out.bars.back().last = number;
        }
        const double open = first, close = number;
        out.days.push_back({open, close, open, close, close - open + 1, opens});
        out.dates.push_back(date);
        out.held.push_back({first, number, false});
        out.list.emplace_back(opens, closes);
    }
    if (!ends_early) return out;
    out.file.resize(out.file.size() - 2);
    out.bars.resize(out.file.size());
    const int ends = out.bars.back().last;
    before = -1;
    for (std::size_t day = 0; day < out.days.size(); ++day) {
        if (out.held[day].first <= ends) continue;
        const Stamp own = period(unit, out.dates[day]);
        if (own != before) out.bars.push_back(out.held[day]);
        else out.bars.back().last = out.held[day].last;
        before = own;
    }
    return out;
}

std::vector<Bar> rows_of(const Data& data, const Scene& scene, Rows given) {
    if (given == Rows::hours) return data.hours;
    if (given != Rows::cut) {
        auto rows = data.days;
        for (std::size_t day = 0; given == Rows::dates && day < rows.size(); ++day)
            rows[day].timestamp = data.dates[day] * day_ms;
        const int week = scene.every_day ? 7 : 5;
        if (given == Rows::gap) rows.erase(rows.begin() + 2 * week, rows.begin() + 3 * week);
        return rows;
    }
    std::vector<Bar> rows;
    for (const Bar& one : data.hours) {
        const Stamp stamp = (one.timestamp - scene.cut * hour) / day_ms * day_ms + scene.cut * hour;
        if (rows.empty() || rows.back().timestamp != stamp) {
            rows.push_back(one);
            rows.back().timestamp = stamp;
        }
        rows.back().high = rows.back().close = one.close;
        rows.back().volume = one.close - rows.back().open + 1;
    }
    return rows;
}

std::string shown(const Held& bar) {
    return std::to_string(bar.first) + '-' + std::to_string(bar.last) + (bar.on_file ? "*" : "");
}

struct Script final : source::PineStrategyHost {
    const std::string unit;
    const Asked how;
    std::vector<std::pair<Bar, Bar>> reads;  // without lookahead and with it
    std::vector<Held> bars;                  // of the chart
    int from_file = 0;                       // how many bars of the file its requests were given

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};
        int& from_file;

        Made(source::PineRuntimeSecurityCursor made, int& given) : cursor(std::move(made)), from_file(given) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
                from_file += bar.volume == 5000;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Scene& scene, char timeframe, Asked asked) : unit(1, timeframe), how(asked) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(scene.hours);
        if (how != Asked::alone) runtime_contexts().enable_history();
    }
    void forget() {
        reads.clear();
        bars.clear();
        from_file = 0;
        now_ = {};
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        const int requests = how == Asked::made ? 0 : how == Asked::alone ? 1 : 2;
        for (int id = 0; id < requests; ++id) register_security_eval(id, unit, input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) (id ? now_.second : now_.first) = bar;
        from_file += bar.volume == 5000;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::uint64_t id = 0; how == Asked::made && id < 2; ++id) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({id, unit, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit, id == 1, false, false), from_file);
            });
            service.advance(handle, runtime_security_frontier());
            (id ? now_.second : now_.first) = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        bars.push_back({static_cast<int>(bar.open), static_cast<int>(bar.close), false});
    }

    std::pair<Bar, Bar> now_{};
};

bool check(const Scene& scene, char unit, const char* chart, Rows given, bool listed, Asked how, bool ends_early) {
    const auto name = std::string(scene.hours) + ", \"" + unit + "\" " + (scene.only_dates ? "with the date" : "cut")
        + " at " + std::to_string(scene.cut) + ":00 UTC" + (scene.official > 0 ? ", with a close of its own" : "")
        + (scene.above > 0 ? ", with other prices" : "") + (ends_early ? ", which end ahead of the chart" : "")
        + ", chart " + chart + (given == Rows::dates ? " of dates" : given == Rows::beside_hours ? " beside hours"
                                : given == Rows::cut ? " of days cut there" : given == Rows::gap ? " without a week"
                                : given == Rows::again ? " behind one of the file's own timeframe" : "")
        + (listed ? ", all days listed" : "")
        + (how == Asked::made ? ", made while it runs" : how == Asked::alone ? ", alone" : ", written in the script");
    const auto data = data_of(scene, unit, ends_early, given == Rows::hours ? 67 : 138);
    const auto rows = rows_of(data, scene, given);
    Script script(scene, unit, how);
    const auto own = "1" + script.unit;
    const std::string input = given == Rows::hours ? "60" : "1D";
    if ((!listed || script.set_symbol_calendar(data.list))
        && (given != Rows::beside_hours
            || script.set_aux_security_feed(data.hours.data(), static_cast<int>(data.hours.size()), "60"))
        && script.set_native_security_feed(script.unit, data.file.data(), static_cast<int>(data.file.size()))) {
        if (given == Rows::again) script.run(rows.data(), static_cast<int>(rows.size()), "1D", own);
        script.forget();
        script.run(rows.data(), static_cast<int>(rows.size()), input, chart);
    }
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const bool ahead : {false, true}) {
        // With lookahead a bar shows from its stamp on, and that can be a chart bar's date.
        if (ahead && (how == Asked::alone || (given == Rows::dates && !scene.only_dates))) continue;
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const Held& of_chart = script.bars[at];
            const Held* found = nullptr;
            for (const Held& bar : data.bars)
                if (ahead ? bar.first <= of_chart.first : bar.last <= of_chart.last) found = &bar;
            if (!scene.only_dates && chart == own) found = &of_chart;
            if (!found || found == data.bars.data()) continue;  // the data begin inside the first one
            const Bar& got = ahead ? script.reads[at].second : script.reads[at].first;
            const bool on_file = got.volume == 5000;
            const auto hour_of = [&](double price) { return static_cast<int>(price - (on_file ? scene.above : 0)); };
            const auto want = shown(*found);
            const auto read = got.volume > 0 ? shown({hour_of(got.open), hour_of(got.close), on_file}) : "nothing";
            if (want == read || wrong++) continue;
            std::cerr << "FAIL [" << name << (ahead ? ", with lookahead" : "") << "] on the chart bar of the hours "
                      << shown(of_chart) << ": expected " << want << ", got " << read;
        }
        if (wrong) std::cerr << "; wrong on " << wrong << " of " << script.reads.size() - 1 << " chart bars\n";
        ok &= !wrong;
    }
    if (!scene.only_dates && chart == own && script.from_file) {
        std::cerr << "FAIL [" << name << "]: expected no bar of the file, got " << script.from_file << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const char unit : {'W', 'M'})
            for (const bool listed : {false, true})
                for (const Asked how : {Asked::written, Asked::made, Asked::alone}) {
                    for (const bool ends_early : {false, true})
                        for (const Rows given : {Rows::openings, Rows::dates})
                            ok &= check(scene, unit, "1D", given, listed, how, ends_early);
                    ok &= check(scene, unit, "1D", Rows::beside_hours, listed, how, false);
                    ok &= check(scene, unit, unit == 'W' ? "1M" : "1W", Rows::openings, listed, how, false);
                    ok &= check(scene, unit, unit == 'W' ? "1W" : "1M", Rows::openings, listed, how, false);
                    ok &= check(scene, unit, "1D", Rows::again, listed, how, false);
                    if (unit == 'W') ok &= check(scene, unit, "1W", Rows::gap, listed, how, false);
                    // Beside hours a cut file has to have the prices of the rows.
                    if (scene.official == 0) ok &= check(scene, unit, "60", Rows::hours, listed, how, false);
                    // Where the days are cut at the stamps of the file, these tell its weeks (mtf.md). Round the clock
                    // the list would name other days than such rows are.
                    if (!scene.only_dates && !(listed && scene.every_day))
                        ok &= check(scene, unit, "1D", Rows::cut, listed, how, false);
                }
    return ok ? 0 : 1;
}
