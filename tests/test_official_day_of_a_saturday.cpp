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

// On a chart of days the exchange's own daily bars can hold one for a Saturday that trades, and "with one the date is
// a day of its own" (docs/pages/mtf.md). Hours that name Monday to Friday put a Monday's night on Friday's evening, so
// the bars of both dates name one session. Each of them belongs to the chart's row of its own date all the same,
// whatever stamp the file has: ahead of the opening it "stands for the session that opens next" (the same page), and at
// midnight it "carries only a date" (docs/pages/timeframes.md). So a request for a day shows the last day of each chart
// bar, of one day or of three, and with lookahead the first one, with the exchange's close. It does so known before the
// run and made during it, and so does a request for a day inside of it. The run doesn't stop.
//
// The data can end with the Saturday while the file goes on. By the hours the chart's last bar lasts to Monday's close
// then, but the file's bar for Monday is still to come, and no request shows its prices.
//
// The dates and the prices are made up: a day opens at its number, and the exchange's bar closes a quarter higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7);  // three weeks from here on
constexpr int saturday = 12, last = 18;

struct Market {
    const char* hours;
    int opens, closes;   // in minutes of the trading date
    int monday_opens;    // behind a Saturday that trades
    int friday_evening;  // where the night of any other Monday opens, in minutes of that Monday; 0: as every day
    const char* zone = "UTC";
    int clock = 0;  // in minutes ahead of UTC. The files' midnight is always that of UTC.
};
constexpr Market markets[]{{"1900-0745,0830-1320:23456", -300, 800, -300, 0},
                           {"1900-0745,0830-1320", -300, 800, -300, 0},
                           {"1500-0500,0845-1345:23456", -540, 825, 525, -3 * 1440 + 900},
                           {"1500-0500,0845-1345", -540, 825, 525, -3 * 1440 + 900},
                           {"0930-1600:23456", 570, 960, 570, 0}};
// The night of a Monday can also open on the evening of such a Saturday.
constexpr Market evening{"1500-0500,0845-1345", -540, 825, -2 * 1440 + 900, -3 * 1440 + 900, "Asia/Taipei", 480};

enum Stamped { at_the_openings, ahead_of_them, at_midnight, at_the_closes };
constexpr const char* stamp_names[]{"at the openings", "an hour ahead of them", "at midnight", "at the closes"};

// The four ways to ask for "D". Behind each of them stands a plain "D" that is asked inside of it.
constexpr struct {
    const char* name;
    bool ahead;
} asked[]{{"\"D\"", false}, {"\"D\" with lookahead", true},
          {"\"D\", made during the run", false}, {"\"D\" with lookahead, made during the run", true}};
constexpr std::size_t ways = std::size(asked), known = 2;

struct Script;
// What generated code builds for a request that is made while the script runs.
struct Made final : RuntimeContextEvaluator {
    Script& script;
    const std::size_t place;
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    Made(Script& owner, std::size_t at, source::PineRuntimeSecurityCursor made)
        : script(owner), place(at), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override;
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> shown = std::vector<Bar>(2 * ways);  // each way, and the one inside of it
    std::vector<std::string> wrong = std::vector<std::string>(2 * ways);
    double from = 0;  // the day from which on the chart bars are compared
    int bars = 0;

    explicit Script(const Market& market) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }
    void ask(std::size_t place, bool ahead) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({place, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(*this, place, make_runtime_security_cursor("D", ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        shown[place] = dynamic_cast<Made&>(service.published(handle)).shown;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t way = 0; way < known; ++way)
            register_security_eval(static_cast<int>(way), "D", input_tf_, asked[way].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto way = static_cast<std::size_t>(id);
        if (complete || asked[way].ahead) shown[2 * way] = bar;
        ask(2 * way + 1, false);
    }
    void on_source_bar(const Bar& chart) override {
        for (std::size_t way = known; way < ways; ++way) ask(2 * way, asked[way].ahead);
        ++bars;
        if (chart.open < 6 || chart.close < from) return;  // the first of them is the week with which the data begin
        for (std::size_t place = 0; place < 2 * ways; ++place) {
            const Bar& got = shown[place];
            const double want = place % 2 ? shown[place - 1].open : asked[place / 2].ahead ? chart.open : chart.close;
            if ((got.open == want && got.close == want + 0.25) || !wrong[place].empty()) continue;
            wrong[place] = "the chart bar of the days " + std::to_string(chart.open) + " to "
                + std::to_string(chart.close) + ": expected the day " + std::to_string(want) + ", got the days "
                + std::to_string(got.open) + " to " + std::to_string(got.close);
        }
    }
};

void Made::consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) {
    cursor.feed(event, [&](const Bar& bar, bool complete) {
        if (complete || cursor.lookahead_on) shown = bar;
        if (place % 2) return;
        const source::PineRuntimeSecurityScope body(script, cursor);
        script.ask(place + 1, false);
    }, [] {});
}

// `cut`: the data end with the Saturday, and the file goes on.
bool check(const Market& market, Stamped rows_stamped, Stamped file_stamped, bool cut, const char* chart) {
    std::vector<Bar> rows, file;
    for (int date = 0; date <= last + 7; ++date) {
        if (date % 7 > 4 && date != saturday) continue;
        const int opens = date == saturday + 2 ? market.monday_opens
            : date % 7 == 0 && market.friday_evening ? market.friday_evening : market.opens;
        const auto stamp = [&](Stamped stamped) {
            return (monday + date) * day + (stamped == at_midnight ? 0 : stamped == at_the_closes
                ? market.closes - market.clock : opens - market.clock - (stamped == ahead_of_them ? 60 : 0)) * minute;
        };
        const double number = static_cast<double>(file.size() + 1);
        if (date <= (cut ? saturday : last)) rows.push_back({number, number, number, number, 1, stamp(rows_stamped)});
        file.push_back({number, number + 0.5, number, number + 0.25, 10, stamp(file_stamped)});
    }
    const std::string name = std::string(market.hours) + ", rows " + stamp_names[rows_stamped] + ", the file "
        + stamp_names[file_stamped] + (cut ? ", the data end with the Saturday" : "") + ", on \"" + chart + '"';
    Script script(market);
    if (rows_stamped == at_the_closes) script.from = 11;  // the Saturday
    const bool taken = script.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    if (!taken || !script.last_error().empty() || script.bars < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: behind " << script.bars << " chart bars '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t place = 0; place < script.wrong.size(); ++place) {
        if (script.wrong[place].empty()) continue;
        std::cerr << "FAIL [" << name << "] " << (place % 2 ? "\"D\" inside " : "") << asked[place / 2].name << ", "
                  << script.wrong[place] << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Stamped rows : {at_the_openings, at_midnight})
            for (const Stamped file : {at_the_openings, ahead_of_them, at_midnight, at_the_closes})
                for (const bool cut : {false, true})
                    for (const char* const chart : {"1D", "3D"}) ok &= check(market, rows, file, cut, chart);
    // The Saturday's row is stamped nearer to Monday's bar on file than to its own there, at midnight in UTC as at its
    // close.
    for (const Stamped rows : {at_the_openings, at_midnight, at_the_closes})
        for (const Stamped file : {at_the_openings, ahead_of_them, at_midnight, at_the_closes})
            for (const char* const chart : {"1D", "3D"}) ok &= check(evening, rows, file, true, chart);
    return ok ? 0 : 1;
}
