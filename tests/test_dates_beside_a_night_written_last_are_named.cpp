#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Dates that are told beside hours whose text has the night behind the day session are "that of the day session. Up to
// 2.0.2 it was the one on which the night behind that session ends" (docs/pages/report-schema.md). So a run says once,
// in the warning `dates_named_by_day_session`, that these dates want a look, and shows the hours: at its start, over
// history and live, for a day off and for a date with hours of its own, with a comma and with a U, with one entry and
// with several, and for the hours of another symbol that the script requests. It says nothing where no date is told,
// where the night stands first, and where no part goes over midnight. The hours and the dates are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t monday = 1'893'974'400'000;  // 7 January 2030 at midnight UTC
constexpr const char *day_first = "0800-1300,1800-0400:23456", *night_first = "1800-0400,0800-1300:23456";
constexpr const char* round_the_clock = "24x7";

struct Scene {
    const char* what;
    const char* hours;            // of the chart's symbol
    const char* told = nullptr;   // the hours of Tuesday, 15 January, or "off", for the chart's symbol
    const char* named = nullptr;  // the hours that the warning shows. None: it doesn't come
    bool live = false;
    const char* other = nullptr;  // the hours of another symbol that the script requests, with that Tuesday off
};
const std::vector<Scene> scenes{
    {"a day off", day_first, "off", day_first},
    {"a day off, live", day_first, "off", day_first, true},
    {"a date with hours of its own", day_first, "0800-1000", day_first},
    {"joined by U", "0800-1300U1800-0400:23456", "off", "0800-1300U1800-0400:23456"},
    {"a second entry alone has its night last", "1800-0400,0800-1300:23456#20300501/0800-1300,1800-0400:23456", "off",
     "1800-0400,0800-1300:23456#20300501/0800-1300,1800-0400:23456"},
    {"no date", day_first},
    {"the night first", night_first, "off"},
    {"an evening that ends before midnight", "0800-1300,1800-2200:23456", "off"},
    {"another symbol", round_the_clock, nullptr, day_first, false, day_first},
    {"another symbol, the night first", round_the_clock, nullptr, nullptr, false, night_first},
    {"both symbols", day_first, "off", day_first, false, "0900-1300,1900-0400:23456"},
};

struct Script final : source::PineStrategyHost {
    bool asks_another = false;
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_another) register_security_eval(0, "TEST:B", "60", input_tf_, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar&) override {}
};

bool check(const Scene& scene) {
    const auto say = [&](const std::string& what) {
        std::cerr << "FAIL [" << scene.what << ", " << scene.hours << "]: " << what << '\n';
        return false;
    };
    Script script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(scene.hours);
    bool taken = true;
    if (scene.told)
        taken = scene.told == std::string("off") ? script.add_session_holiday(20300115)
                                                 : script.add_session_correction(20300115, scene.told);
    if (scene.other) {
        script.asks_another = true;
        for (const auto& [name, value] : std::vector<std::pair<std::string, std::string>>{
                 {"timezone", "UTC"}, {"session", scene.other}, {"session_holidays", "20300115"}})
            taken = taken && script.set_symbol_facts("TEST:B", name, value);
        taken = taken && script.set_symbol_feed("TEST:B", "60", nullptr, nullptr, 0);
    }
    if (!taken) return say("the run doesn't take what it is told: " + script.last_error());
    std::vector<Bar> rows;  // the hours of Monday's day session
    for (int at = 8; at < 13; ++at) rows.push_back({100, 100, 100, 100, 1, monday + at * hour});
    if (scene.live)
        taken = script.stream_begin(rows.data(), static_cast<int>(rows.size()), "60", "60")
            && script.stream_end(false);
    else
        script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!taken || !script.last_error().empty()) return say("the run stops: " + script.last_error());

    std::size_t count = 0;
    std::string named;
    const auto all = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (const auto& warning : all.items) {
        if (warning.at("code").text() != "dates_named_by_day_session") continue;
        ++count;
        named = warning.at("args").at("session").text();
        if (warning.at("args").at("hint").text().find("Check these dates") == std::string::npos)
            return say("the warning doesn't say what to do");
    }
    if (count != (scene.named ? 1U : 0U)) return say("the warning comes " + std::to_string(count) + " times");
    if (scene.named && named != scene.named) return say("the warning shows the hours " + named);
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}
