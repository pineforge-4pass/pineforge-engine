#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The feeds of the requests can go on behind the run's own data, as hours up to today do beside days up to yesterday.
// For the run that is the future: "No request shows what lies there" (docs/pages/mtf.md), neither on the last chart bar
// nor with lookahead, where a week or a month is read to its end. So each request shows what it shows beside feeds that
// end with the data. The chart is made of the run's own bars, and its last one ends at the break of the day, or the run
// joins it, and the data end inside its last bar or with it. The hours and the prices are made up: each half hour
// trades at its own number, and nothing trades on a weekend.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr char hours[] = "0900-1130,1230-1500";
constexpr int opens[]{540, 750}, closes[]{690, 900};  // its two parts, in minutes of the day

struct Scene {
    const char *input, *chart, *feed, *finer;  // the run's bars, its chart's, and those of its one or two feeds
    int from, rows;                            // the run's bars among all of them: the first one's place, and how many
    bool forming, dated;                       // the last chart bar still is; the run's days are stamped at midnight
};
constexpr Scene scenes[]{{"240", "240", "60", "30", 0, 45, false, false},  // up to a morning
                         {"60", "240", "30", "", 0, 134, false, false},    // up to the second hour of a morning
                         {"60", "1D", "30", "", 0, 136, false, false},     // up to a day's noon
                         {"1D", "1W", "60", "30", 0, 43, false, false},    // up to a Wednesday
                         {"1D", "1M", "60", "30", 0, 43, false, true},     // up to a day in March
                         {"1W", "2W", "1D", "60", 0, 7, false, false},     // up to the first week of two or the second
                         {"1W", "2W", "1D", "60", 0, 8, false, false},
                         {"1M", "3M", "1D", "60", 0, 4, false, false},     // up to the first month of a quarter
                         {"1D", "1W", "60", "30", 0, 43, true, false},
                         {"1D", "1W", "60", "30", 0, 41, true, true},      // up to a Monday
                         // From 8 January to 1 February: the first month that begins with the data does so inside the
                         // forming bar. Reading on to it must come to an end.
                         {"1D", "1W", "60", "30", 5, 19, true, false}};

// From Monday, 1 January 2029, into October.
std::vector<Bar> half_hours() {
    std::vector<Bar> rows;
    for (std::int64_t day = 0; day < 280; ++day) {
        if (day % 7 > 4) continue;
        const Stamp midnight = (native_calendar::native_civil_days(2029, 1, 1) + day) * kMsPerDay;
        for (int part = 0; part < 2; ++part)
            for (int minute = opens[part]; minute < closes[part]; minute += 30) {
                const double price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, midnight + minute * Stamp{60'000}});
            }
    }
    return rows;
}

std::vector<Bar> bars_of(const std::vector<Bar>& halves, const std::string& timeframe) {
    std::vector<Bar> bars;
    std::int64_t period = -1;
    for (const Bar& half : halves) {
        const std::int64_t date = half.timestamp / kMsPerDay;
        const int minute = static_cast<int>(half.timestamp % kMsPerDay / 60'000);
        std::int64_t its = date;
        if (timeframe == "1W") its = (date + 3) / 7;  // the first date of all was a Thursday
        else if (timeframe == "1M") its = native_calendar::native_civil_date(date).month;
        else if (timeframe != "1D")
            its = half.timestamp - (minute - opens[minute < opens[1] ? 0 : 1]) % std::stoi(timeframe) * Stamp{60'000};
        if (its != period) {
            period = its;
            bars.push_back(half);
            continue;
        }
        Bar& bar = bars.back();
        bar.high = bar.close = half.close;
        bar.volume += 1;
    }
    return bars;
}

struct Request {
    std::string timeframe;
    bool ahead, array;
};
std::vector<Request> requests_of(const Scene& scene) {
    std::vector<Request> requests{{scene.feed, false, true}};
    for (const bool ahead : {false, true}) {
        for (const char* const timeframe : {scene.feed, scene.chart, "1W", "1M", "12M"})
            requests.push_back({timeframe, ahead, false});
        if (*scene.finer) requests.push_back({scene.finer, ahead, false});
    }
    return requests;
}

// The half hours that a requested bar or an array holds.
struct Shown {
    int first = 0, last = 0, count = 0;
    void add(const Bar& bar) {
        if (!count) first = static_cast<int>(bar.open);
        last = static_cast<int>(bar.close);
        count += static_cast<int>(bar.volume);
    }
    bool operator==(const Shown& other) const {
        return first == other.first && last == other.last && count == other.count;
    }
    std::string text() const {
        if (!count) return "nothing";
        return std::to_string(first) + '-' + std::to_string(last) + " (" + std::to_string(count) + ')';
    }
};

// Each request stands in the script's text once, and is made once more while the script runs.
struct Script final : source::PineStrategyHost {
    std::vector<std::vector<Shown>> reads;  // by the chart bar

    explicit Script(const Scene& scene)
        : finer_(scene.finer), requests_(requests_of(scene)), current_(requests_.size()), selected_(current_) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    struct Made final : RuntimeContextEvaluator {
        Script& script;
        source::PineRuntimeSecurityCursor cursor;
        Shown shown{};

        Made(Script& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                if (!cursor.lower_array) shown = {};
                shown.add(bar);
            }, [&] {
                if (cursor.lower_array) shown = {};
            });
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };
    std::string finer_;
    std::vector<Request> requests_;
    // A generated script keeps a second value of a request, and asks which one to read.
    std::vector<Shown> current_, selected_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const Request& request : requests_) {
            if (request.array) register_security_lower_tf_eval(id++, request.timeframe, input_tf_);
            else register_security_eval(id++, request.timeframe, input_tf_, request.ahead);
        }
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        const auto place = static_cast<std::size_t>(id);
        if (!requests_[place].array || security_lower_tf_sub_bar_index(id) == 0) current_[place] = {};
        current_[place].add(bar);
        if (current_request_delivery(id).eligible) selected_[place] = current_[place];
    }
    void clear_security(int id) override { current_[static_cast<std::size_t>(id)] = {}; }
    void on_source_bar(const Bar&) override {
        auto shown = current_;
        for (std::size_t i = 0; i < shown.size(); ++i)
            if (current_request_read(static_cast<int>(i)).action == source::PineRequestReadAction::Selected)
                shown[i] = selected_[i];
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests_.size(); ++i) {
            const Request& request = requests_[i];
            // The second feed serves the requests that stand in the script's text.
            if (request.timeframe == finer_) continue;
            const auto handle = service.get_or_create({i + 1, request.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    *this, make_runtime_security_cursor(request.timeframe, request.ahead, false, request.array));
            });
            service.advance(handle, runtime_security_frontier());
            shown.push_back(dynamic_cast<Made&>(service.published(handle)).shown);
        }
        reads.push_back(std::move(shown));
    }
};

bool play(Script& script, const Scene& scene, const std::vector<Bar>& input, const std::vector<Bar>& halves) {
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    const auto feed = bars_of(halves, scene.feed);
    const auto finer = *scene.finer ? bars_of(halves, scene.finer) : std::vector<Bar>{};
    const bool taken = script.set_aux_security_feed(feed.data(), count(feed), scene.feed)
        && (finer.empty() || script.set_aux_security_finer_feed(finer.data(), count(finer), scene.finer))
        && (!scene.forming || script.set_realtime_tail(true, 0));
    if (taken) script.run(input.data(), count(input), scene.input, scene.chart);
    return taken && script.last_error().empty() && !script.reads.empty();
}

bool check(const Scene& scene, const std::vector<Bar>& halves) {
    const auto all = bars_of(halves, scene.input);
    std::vector<Bar> input(all.begin() + scene.from, all.begin() + scene.from + scene.rows);
    if (scene.dated)
        for (Bar& bar : input) bar.timestamp -= bar.timestamp % kMsPerDay;
    const int known = static_cast<int>(input.back().close);  // the last half hour of the run's data
    const std::string name = std::string("[chart ") + scene.chart + (scene.forming ? ", its last bar forming," : "")
        + " of " + std::to_string(scene.rows) + " bars of " + scene.input + (scene.dated ? " at midnight" : "")
        + ", feeds " + scene.feed + ' ' + scene.finer + "] ";

    Script goes_on(scene), ends(scene);
    const bool played = play(goes_on, scene, input, halves)
        && play(ends, scene, input, std::vector<Bar>(halves.begin(), halves.begin() + known))
        && goes_on.reads.size() == ends.reads.size();
    if (!played) {
        std::cerr << "NOT COMPARED " << name << goes_on.reads.size() << " chart bars, '" << goes_on.last_error()
                  << "', and " << ends.reads.size() << " beside feeds that end with the data, '" << ends.last_error()
                  << "'\n";
        return false;
    }

    const auto requests = requests_of(scene);
    std::vector<std::string> names;
    for (const char* const made : {"", ", made during the run"})
        for (const Request& request : requests)
            if (!*made || request.timeframe != scene.finer)
                names.push_back('"' + request.timeframe + '"' + (request.array ? " as an array" : "")
                                + (request.ahead ? " with lookahead" : "") + made);
    // A year that begins with the data is read to its end, which is that of the data. The chart bar ahead of a forming
    // week doesn't know that week yet (test_lookahead_periods_held). One has fifty half hours.
    const int year = scene.forming ? (known - 1) / 50 * 50 : known;
    bool right = true;
    for (std::size_t i = 0; i < names.size(); ++i) {
        int wrong = 0;
        std::string first;
        for (std::size_t bar = 0; bar < ends.reads.size(); ++bar) {
            const Shown &want = ends.reads[bar][i], &got = goes_on.reads[bar][i];
            const bool whole_year = !scene.from && bar + 1 == ends.reads.size()
                && names[i].rfind("\"12M\" with lookahead", 0) == 0;
            if (got == want && got.last <= known && (!whole_year || got.last == year)) continue;
            if (wrong++) continue;
            first = "bar " + std::to_string(bar + 1) + ": expected " + want.text() + ", got " + got.text();
        }
        if (!wrong) continue;
        right = false;
        std::cerr << "FAIL " << name << "the data end with " << known << ", " << names[i] << ": " << wrong << " of "
                  << ends.reads.size() << " chart bars, first " << first << '\n';
    }
    return right;
}
}  // namespace

int main() {
    const auto halves = half_hours();
    bool right = true;
    for (const Scene& scene : scenes) right = check(scene, halves) && right;
    return right ? 0 : 1;
}
