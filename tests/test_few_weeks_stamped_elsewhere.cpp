#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange's weeks or months can lie alone beside a run of twelve days, or of three weeks. Then the file has two
// bars there. The midnight of another place can have written their stamps, some hours behind the opening of the first
// day, and still "each of them begins with its session. That opening is its `time` then, and with lookahead on it shows
// from there" (docs/pages/mtf.md), if it opens at the price of the first row of that day and not at that of the row at
// its stamp. On hours without a close between two days, and round the clock, the hours don't say it, so these two
// prices do. The rows ahead of the first stamp are of the first week then and no week of their own, and those ahead of
// the second stamp are of the second week. The clocks of that place can change between the two, so that the second one
// lies an hour earlier. The first one can be midnight in UTC, which names a date by itself, and only the second one
// needs the prices then. A request in the script's text and one that the script makes while it runs have the same bars,
// on a chart of an hour, on one of four hours and on one of days that the run joins. The dates and the prices are made
// up: the rows of an hour count from 1 on, and each trades at its number and a little below it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr Stamp first_monday = on(1, 3);

// The hours of a market and the stamps of its file, each counted from the midnight of the date for which it trades.
struct Market {
    const char *hours, *zone;
    int behind_utc, opens, closes, stamped;
    bool every_date;  // whether it trades on a weekend, too
};
constexpr Market markets[]{{"24x7", "Etc/GMT", 0, 0, 24, 5, true}, {"1700-1700", "Etc/GMT+5", 5, -7, 17, -5, false}};

// The data begin with the first day of a week or of a month. One that has begun ahead of them "is absent" (recorded on
// TradingView, test_issue_1283_partial_first_bucket.cpp).
struct Scene {
    const char* unit;
    Stamp from, until;
    int change = 0;  // of the clocks that stamp the file, in hours, from its first bar to its second one
};
constexpr Scene scenes[]{{"W", on(10, 3), on(10, 14)},
                         {"M", on(9, 1), on(10, 12)},
                         {"W", on(10, 3), on(10, 14), -1},
                         {"M", on(9, 1), on(10, 12), -1}};

Stamp period(const std::string& unit, Stamp date) {
    return unit == "W" ? (date - first_monday) / 7 : native_calendar::native_civil_date(date).month;
}

struct Data {
    std::vector<Bar> rows, file;
    std::vector<Stamp> opens;  // when the first day of each bar on file opens
};
Data data_of(const Market& market, const Scene& scene) {
    Data out;
    Stamp before = 0;
    for (Stamp date = scene.from; date <= scene.until; ++date) {
        if ((date - first_monday) % 7 > 4 && !market.every_date) continue;
        const Stamp midnight = (date * 24 + market.behind_utc) * hour;
        for (int at = market.opens; at < market.closes; ++at) {
            const auto number = static_cast<double>(out.rows.size() + 1);
            const Bar row{number, number, number - 0.25, number, 1, midnight + at * hour};
            out.rows.push_back(row);
            const auto its = period(scene.unit, date);
            if (out.file.empty() || its != before) {
                const int stamped = market.stamped + (out.file.empty() ? 0 : scene.change);
                out.opens.push_back(row.timestamp);
                out.file.push_back(row);
                out.file.back().timestamp = midnight + stamped * hour;
            } else {
                Bar& bar = out.file.back();
                bar.high = bar.close = number;
                bar.volume += 1;
            }
            before = its;
        }
    }
    return out;
}

struct Script final : source::PineStrategyHost {
    const std::string unit;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Bar>> reads;  // by chart bar, with lookahead and without
    std::vector<Bar> chart;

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

    Script(const Market& market, const char* requested, bool made) : unit(requested), during(made), now_(2) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; !during && i < 2; ++i) register_security_eval(i, unit, input_tf_, i == 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 0) now_[static_cast<std::size_t>(id)] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < 2; ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, unit, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit, i == 0, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        chart.push_back(bar);
    }

    std::vector<Bar> now_;
};

bool check(const Market& market, const Scene& scene, const char* timeframe, bool during) {
    const auto data = data_of(market, scene);
    const auto name = std::string(market.hours) + ", " + std::to_string(data.file.size()) + " bars of " + scene.unit
        + " on file" + (scene.change ? " with a change of the clocks between them" : "") + ", a chart of " + timeframe
        + (during ? ", made while it runs" : ", written in the script");
    Script script(market, scene.unit, during);
    if (script.set_native_security_feed(scene.unit, data.file.data(), static_cast<int>(data.file.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", timeframe);
    if (data.file.size() != 2 || !script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    // The data can begin inside the first bar, so its time isn't compared.
    const auto number = [](double price) { return static_cast<int>(price); };
    const auto text = [&](const Bar& bar, Stamp time) {
        const bool first = bar.open == data.file.front().open;
        return "rows " + std::to_string(number(bar.open)) + '-' + std::to_string(number(bar.close))
            + (first ? "" : " from hour " + std::to_string((time - data.rows.front().timestamp) / hour));
    };
    bool ok = true;
    for (std::size_t i = 0; i < 2; ++i) {
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const Bar& of_chart = script.chart[at];
            std::string want = "nothing";
            for (std::size_t bar = 0; bar < data.file.size(); ++bar)
                if (i == 0 ? data.opens[bar] <= of_chart.timestamp : data.file[bar].close <= of_chart.close)
                    want = text(data.file[bar], data.opens[bar]);
            const Bar& read = script.reads[at][i];
            const auto got = read.timestamp ? text(read, read.timestamp) : "nothing";
            if (want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] " << (i == 0 ? "with" : "without") << " lookahead on the chart bar of "
                      << text(of_chart, of_chart.timestamp) << ": expected " << want << ", got " << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() - 1 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Scene& scene : scenes)
            for (const char* const timeframe : {"60", "240", "1D"})
                for (const bool during : {false, true}) ok &= check(market, scene, timeframe, during);
    return ok ? 0 : 1;
}
