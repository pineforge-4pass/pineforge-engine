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

// The exchange's weeks or months can lie alone beside a short run, with two bars on file, and the midnight of another
// place can have written their stamps. "Where a file stamps its weeks or months on the last date of the one before, as
// at 16:00 UTC, each counts for the next one and is over with it at the latest" (docs/pages/mtf.md). Such a stamp can
// lie in the middle of that date's session, as at 13:00 on a Friday that trades up to 13:45 and whose evening opens the
// next week. Then the date has rows on both sides of it, and two prices tell where the bar opens: at the first one
// behind that date, while the bar before closes at the date's last one. Where the file has closes of the exchange's
// own, that bar closes much nearer to the last price than to the one ahead of the stamp. Or the bar behind it lacks the
// prices that the date has from the stamp on. So without lookahead a request shows a week or a month with its last row,
// and not a day earlier. The last bar on file can have prices from behind the end of the data, and none of them shows
// without lookahead. On a chart of days a request for shorter bars with lookahead shows the first of them, and a week
// that is asked for inside of it is one that was over by then. With lookahead a week or a month shows from its own
// opening on. The dates and the prices are made up: the k-th row opens and closes at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr Stamp first_monday = on(1, 3);
constexpr int weekday(Stamp date) { return static_cast<int>(((date - first_monday) % 7 + 7) % 7); }

// Two parts of a trading day at most, in minutes from the midnight of a date: that of the trading date before for
// `night`, and its own one for the other.
struct Part {
    int from = 0, until = 0;
};
struct Market {
    const char *hours, *zone;
    int behind_utc;  // in minutes
    Part night, day;
    int length;     // of a row, in minutes
    int stamped;    // the stamp of a bar, from the midnight of the date behind the one on which it lies
    bool weekends;  // whether it trades on them, too
    const char *rows, *shorter;  // the timeframe of a row, and that of a request around the week or the month
};
constexpr Market markets[]{
    {"1500-0500,0845-1345:23456", "Etc/GMT-8", -480, {900, 1740}, {525, 825}, 15, -660, false, "15", "30"},
    {"1700-1600", "Etc/GMT+6", 360, {1020, 2400}, {}, 60, -900, false, "60", "120"},
    {"0930-1600", "Etc/GMT+5", 300, {}, {570, 960}, 30, -780, false, "30", "60"},
    {"24x7", "Etc/GMT", 0, {}, {0, 1440}, 60, -480, true, "60", "120"}};

// The first date of the first bar on file, with which the data begin, their last date and that of the second bar.
struct Scene {
    std::string unit;
    Stamp from, until, file_until;
};
const Scene weeks{"W", on(10, 3), on(10, 12), on(10, 14)}, months{"M", on(11, 1), on(12, 7), on(12, 14)};

struct Held {
    Bar bar;
    int first, last;  // the numbers of its rows
    Stamp opens;
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Held> file;
};
// `goes_on`: whether the second bar has the dates behind the data, too. `own_closes`: whether the file has closes of
// the exchange's own, a quarter above the last price. `swings`: whether each row swings so widely that only its open
// and its close tell it from the others. Else the bar behind a stamp lacks the prices that the date has there.
Data data_of(const Market& market, const Scene& scene, bool goes_on, bool own_closes, bool swings) {
    Data out;
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 + minutes + market.behind_utc) * minute; };
    const auto period = [&](Stamp date) {
        return scene.unit == "W" ? (date - first_monday) / 7 : Stamp{native_calendar::native_civil_date(date).month};
    };
    int number = 0;
    Stamp held = -1, before = scene.from - 1;
    while (!market.weekends && weekday(before) > 4) --before;
    for (Stamp date = scene.from; date <= (goes_on ? scene.file_until : scene.until); ++date) {
        if (weekday(date) > 4 && !market.weekends) continue;
        // A night in one stretch with its day lies on the evening right in front of it, also behind a weekend.
        const Stamp evening = market.day.until ? before : date - 1;
        const auto trade = [&](Stamp from, const Part& part) {
            for (int minutes = part.from; minutes < part.until; minutes += market.length) {
                const double price = ++number, high = swings ? 100'000 : price, low = swings ? 0.5 : price;
                const Bar row{price, high, low, price, 1, at(from, minutes)};
                if (date <= scene.until) out.rows.push_back(row);
                if (out.file.empty() || period(date) != held) {
                    held = period(date);
                    out.file.push_back({row, number, number, row.timestamp});
                    out.file.back().bar.timestamp = at(before + 1, market.stamped);
                    continue;
                }
                Held& whole = out.file.back();
                whole.bar.high = std::max(whole.bar.high, high);
                whole.bar.close = price;
                whole.bar.volume += 1;
                whole.last = number;
            }
        };
        trade(evening, market.night);
        trade(date, market.day);
        before = date;
    }
    for (Held& whole : out.file) {
        if (!own_closes) break;
        whole.bar.close += 0.25;
        whole.bar.high = std::max(whole.bar.high, whole.bar.close);
    }
    return out;
}

// The requests: the week or the month without lookahead and with it, and the first one inside of a request for shorter
// bars with lookahead.
enum Asked { plain, ahead, inside, requests };
constexpr const char* names[]{"without lookahead", "with lookahead", "inside a request for shorter bars"};

struct Script final : source::PineStrategyHost {
    const std::string unit, shorter;
    const bool during;                    // whether the requests are made while the script runs
    std::vector<std::vector<Bar>> reads;  // by chart bar
    std::vector<Bar> chart;

    Script(const Market& market, const Scene& scene, bool made)
        : unit(scene.unit), shorter(market.shorter), during(made), now_(requests) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }
    Bar ask(std::uint64_t place, const std::string& timeframe, bool lookahead, bool around);

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; !during && id < requests; ++id)
            register_security_eval(id, id == inside ? shorter : unit, input_tf_, id != plain, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        const Bar value = id == inside ? ask(requests, unit, false, false) : bar;
        if (!complete && id == plain) return;
        now_[place] = value;
        if (id == inside && current_request_delivery(id).eligible) selected_ = value;
    }
    void on_source_bar(const Bar& bar) override {
        for (int id = 0; during && id < requests; ++id)
            now_[static_cast<std::size_t>(id)] = ask(static_cast<std::uint64_t>(id), id == inside ? shorter : unit,
                                                     id != plain, id == inside);
        reads.push_back(now_);
        if (!during && current_request_read(inside).action == source::PineRequestReadAction::Selected)
            reads.back()[inside] = selected_;
        chart.push_back(bar);
    }

    std::vector<Bar> now_;
    Bar selected_{};
};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    Script& script;
    const bool ahead_of_time, around;
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{}, selected{};

    Made(Script& owner, bool lookahead, bool outer, source::PineRuntimeSecurityCursor made)
        : script(owner), ahead_of_time(lookahead), around(outer), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            const Bar value = around ? script.ask(requests, script.unit, false, false) : bar;
            if (!complete && !ahead_of_time) return;
            shown = value;
            if (script.current_request_delivery(cursor).eligible) selected = value;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

Bar Script::ask(std::uint64_t place, const std::string& timeframe, bool lookahead, bool around) {
    auto& service = runtime_contexts();
    const auto handle = service.get_or_create({place, timeframe, service.active_context()}, [&] {
        return std::make_unique<Made>(*this, lookahead, around,
                                      make_runtime_security_cursor(timeframe, lookahead, false, false));
    });
    service.advance(handle, runtime_security_frontier());
    const auto& made = dynamic_cast<const Made&>(service.published(handle));
    return current_request_read(made.cursor).action == source::PineRequestReadAction::Selected ? made.selected
                                                                                               : made.shown;
}

bool check(const Market& market, const Scene& scene, bool goes_on, bool own_closes, bool swings, bool of_days,
           bool during) {
    const auto data = data_of(market, scene, goes_on, own_closes, swings);
    const std::string timeframe = of_days ? "1D" : market.rows;
    const auto name = std::string(market.hours) + ", two bars of " + scene.unit + " on file"
        + (goes_on ? " that go on behind the data" : "") + (own_closes ? ", closes of the exchange's own" : "")
        + (swings ? ", rows that swing widely" : "")
        + ", a chart of " + timeframe + (during ? ", made while it runs" : ", written in the script");
    std::vector<Bar> file;
    for (const Held& one : data.file) file.push_back(one.bar);
    Script script(market, scene, during);
    if (script.set_native_security_feed(scene.unit, file.data(), static_cast<int>(file.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), market.rows, timeframe);
    if (file.size() != 2 || !script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto number = [](double price) { return static_cast<int>(price); };
    // The data can begin inside the first bar, so its time isn't compared.
    const auto text = [&](const Bar& bar, Stamp time) {
        return "rows " + std::to_string(number(bar.open)) + '-' + std::to_string(number(bar.close))
            + (bar.open == file.front().open ? "" : " from minute "
                                                       + std::to_string((time - data.rows.front().timestamp) / minute));
    };
    bool ok = true;
    for (int id = 0; id < requests; ++id) {
        if (id == inside && !of_days) continue;  // a chart of the rows has no shorter bars
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t place = 0; place + 1 < script.reads.size(); ++place) {
            const Bar& of_chart = script.chart[place];
            std::string want = "nothing";
            for (const Held& one : data.file)
                if (id == ahead ? one.opens <= of_chart.timestamp
                                : id == plain ? one.last <= number(of_chart.close) : one.last < number(of_chart.open))
                    want = text(one.bar, one.opens);
            const Bar& read = script.reads[place][static_cast<std::size_t>(id)];
            const auto got = read.timestamp ? text(read, read.timestamp) : "nothing";
            if (want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] " << names[id] << " on the chart bar of "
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
    // `own_closes` and `swings`: one of them hides a price that tells it, and both leave the nearest close.
    constexpr std::pair<bool, bool> prices[]{{false, true}, {true, false}, {true, true}};
    for (const Market& market : markets)
        for (const Scene* const scene : {&weeks, &months}) {
            // The other two open their weeks behind a Sunday's stamp, and nothing trades there.
            if (scene == &weeks && !market.weekends && !(market.night.until && market.day.until)) continue;
            for (const bool goes_on : {true, false})
                for (const auto& [own_closes, swings] : prices)
                    for (const bool of_days : {true, false})
                        for (const bool during : {false, true})
                            ok &= check(market, *scene, goes_on, own_closes, swings, of_days, during);
        }
    return ok ? 0 : 1;
}
