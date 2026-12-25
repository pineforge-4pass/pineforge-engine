#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

// What the script asks on each bar: whether it is one of early or late trading, on the chart or on the bars of
// symbol B in a request, or whether it is the first or the last one of its day, or the last one of its regular hours.
enum class Asks {
    nothing, early_or_late, early_or_late_of_another, first_bar, last_bar, last_bar_of_another, last_regular_bar
};

struct Host final : source::PineStrategyHost {
    Asks asks = Asks::nothing;

    bool asks_for_another() const {
        return asks == Asks::early_or_late_of_another || asks == Asks::last_bar_of_another;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_for_another()) register_security_eval(0, "B", input_tf_, input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override {
        if (asks == Asks::early_or_late_of_another) ask_early_or_late(bar);
        if (asks == Asks::last_bar_of_another) (void)bool(session_islastbar_);
    }
    void on_source_bar(const Bar& bar) override {
        if (asks == Asks::early_or_late) ask_early_or_late(bar);
        if (asks == Asks::first_bar) (void)bool(session_isfirstbar_);
        if (asks == Asks::last_bar) (void)bool(session_islastbar_);
        if (asks == Asks::last_regular_bar) (void)bool(session_islastbar_regular_);
    }
    void ask_early_or_late(const Bar& bar) const {
        const auto &hours = syminfo_.session, &zone = syminfo_.timezone;
        (void)pine_session_ispremarket(hours, zone, bar.timestamp);
        (void)pine_session_ispostmarket(hours, zone, bar.timestamp);
    }

    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }
};

const Bar bars[] = {{100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60000},
                    {100, 101, 99, 100, 1, 120000}};

// These are the five defaults in SymInfo, in the order the warning names them.
constexpr auto all = R"({"session":"24x7","timezone":"UTC","mintick":0.01,"pointvalue":1,"currency":"USD"})";
constexpr auto except_tick = R"({"session":"24x7","timezone":"UTC","pointvalue":1,"currency":"USD"})";

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

// The warning as the report has it. Its hint goes on where the hours of early and late trading are among the facts.
std::string warning(const std::string& facts, bool usual_hours = false) {
    return R"({"args":{"facts":)" + facts + R"(,"hint":"give them in the --syminfo file, or before the run)"
        R"( with the strategy_set_syminfo functions)"
        + (usual_hours ? ". Not told: hours of early and late trading, 0400-2000 taken; set extended_hours" : "")
        + R"("},"code":"symbol_facts_by_default"})";
}

void expect(Host& host, const std::string& facts) {
    const std::string wanted = facts.empty() ? "[]" : '[' + warning(facts) + ']';
    const char* got = strategy_get_run_warnings(host.handle());
    require(got && wanted == got, "expected " + wanted + ", got " + (got ? got : "null"));
}

void history(Host& host, const std::string& facts) {
    host.run(bars, 3, "1", "1");
    require(host.last_run_status() == 0, host.last_error());
    expect(host, facts);
}

void defaults_and_explicit_values() {
    Host missing;
    expect(missing, "");
    history(missing, all);

    Host supplied;
    supplied.set_syminfo_session("24x7");
    supplied.set_syminfo_timezone("UTC");
    supplied.set_syminfo_mintick(0.01);
    supplied.set_syminfo_pointvalue(1);
    require(supplied.set_syminfo_string("currency", "USD"), "setting currency");
    history(supplied, "");
    require(missing.broker_state_hash() == supplied.broker_state_hash(),
            "naming the defaults changed the state hash");
}

void same_handle() {
    Host host;
    require(strategy_set_syminfo_string(host.handle(), "timezone", "UTC") == 0, "setting timezone");
    require(strategy_set_syminfo_string(host.handle(), "currency", "USD") == 0, "setting currency");
    strategy_set_syminfo_metadata(host.handle(), "mintick", 0.01);
    strategy_set_syminfo_metadata(host.handle(), "pointvalue", 1);
    history(host, R"({"session":"24x7"})");
    history(host, R"({"session":"24x7"})");
    require(host.set_syminfo_string("session", "24x7"), "setting session");
    history(host, "");
}

// A program that hands run() the whole record of its symbol gives every fact in it.
void whole_record() {
    Host host;
    host.run(bars, 3, "1", "1", {}, SymInfo{});
    require(host.last_run_status() == 0, host.last_error());
    expect(host, "");
}

void price_steps() {
    Host pair;
    pair.set_syminfo_metadata("pricescale", 100);
    history(pair, all);
    pair.set_syminfo_metadata("minmove", 1);
    history(pair, except_tick);

    Host bands;
    const double threshold[] = {100};
    const double ticks[] = {0.01, 0.05};
    bands.set_price_tick_table(threshold, ticks, 1);
    history(bands, except_tick);
    bands.set_price_tick_table(nullptr, nullptr, 0);
    history(bands, all);
}

void live() {
    Host host;
    strategy_set_syminfo_timezone(host.handle(), "UTC");
    strategy_set_syminfo_pointvalue(host.handle(), 1);
    require(strategy_set_syminfo_string(host.handle(), "currency", "USD") == 0, "setting currency");
    require(host.stream_begin(bars, 2, "1", "1"), "starting the stream");
    constexpr auto facts = R"({"session":"24x7","mintick":0.01})";
    expect(host, facts);
    require(host.stream_push_bar(bars[2]), "adding a live bar");
    expect(host, facts);
    require(host.stream_end(), "ending the stream");
}

// The hours of early and late trading are a fact of the symbol, too. The run takes 04:00 to 20:00 where nobody told
// them, and says so only where a bar goes by them. On every market session.ispremarket and session.ispostmarket are
// true by them (docs/pages/mtf.md), an early or a late bar can be the first or the last one of its day, and on an
// extended chart that is the one that reaches 20:00. The word is for a script that reads one of these: the run works
// them out for itself, too. No bar tells the kind of a chart by them, in New York as elsewhere.
void hours_of_early_and_late_trading() {
    struct Row {
        const char *name, *zone, *hours;
        int opens, closes, beside;  // in minutes from midnight UTC: the hours, and a bar that stands beside them
        int dates;
        int shown;                // so many of the last dates have that bar
        const char *told, *kind;  // by the host: extended_hours and session_kind
        Asks asks;
        const char* facts;        // that the run names, or none
        bool step = true;         // the host gives the price step
        bool on_each_date = false;  // the run goes by these hours on each date, and not only on the last one
    };
    constexpr auto none = Asks::nothing, word = Asks::early_or_late, last_bar = Asks::last_bar;
    constexpr auto york = "America/New_York", alone = R"({"extended_hours":"0400-2000"})";
    std::string wrong;
    // In winter 09:30 to 16:00 in New York is 14:30 to 21:00 UTC.
    for (const Row& row : std::vector<Row>{
             // expectation corrected: the warning -> none, because without told hours no bar shows any more that the
             // chart has early and late trading (docs/pages/live-surface.md).
             {"a share in New York with an early bar", york, "0930-1600", 870, 1260, 840, 3, true, "", "", none, ""},
             {"the same, its early and late hours told", york, "0930-1600", 870, 1260, 840, 3, true, "0400-2000", "",
              word, ""},
             {"the same, told as a regular chart", york, "0930-1600", 870, 1260, 840, 3, true, "", "regular", none, ""},
             {"the same, and the script asks for early trading", york, "0930-1600", 870, 1260, 840, 3, true, "",
              "regular", word, alone},
             {"an early bar on one date of 24", york, "0930-1600", 870, 1260, 840, 24, true, "", "", none, ""},
             {"a share in New York without early or late bars", york, "0930-1600", 870, 1260, 840, 3, false, "", "",
              word, ""},
             {"another market with a late bar", "UTC", "0800-1200", 480, 720, 750, 3, true, "", "", word, alone},
             {"the same, and nobody asks for it", "UTC", "0800-1200", 480, 720, 750, 3, true, "", "", none, ""},
             {"the same with its early and late hours told", "UTC", "0800-1200", 480, 720, 750, 3, true, "0700-1300",
              "", word, ""},
             {"another market with an early bar", "UTC", "0800-1200", 480, 720, 450, 3, true, "", "", word, alone},
             // The run has named the price step at its start. One warning names both.
             {"beside another fact that nobody gave", "UTC", "0800-1200", 480, 720, 750, 3, true, "", "", word,
              R"({"mintick":0.01,"extended_hours":"0400-2000"})", false},
             // The facts are those of the chart's symbol alone.
             {"late bars of another symbol", "UTC", "0800-1200", 480, 720, 750, 3, true, "0700-1300", "",
              Asks::early_or_late_of_another, ""},
             {"the last bar of another symbol, told as extended", "UTC", "0800-1200", 480, 720, 750, 3, true,
              "0700-1300", "", Asks::last_bar_of_another, ""},
             // The bar at 11:30 is no last one, because the late trading goes on.
             {"an extended chart, and the script asks for the last bar", "UTC", "0800-1200", 480, 720, 750, 3, true, "",
              "extended", last_bar, alone, true, true},
             {"the same, its early and late hours told", "UTC", "0800-1200", 480, 720, 750, 3, true, "0700-1300",
              "extended", last_bar, ""},
             {"an extended chart, and nobody asks", "UTC", "0800-1200", 480, 720, 1170, 3, true, "", "extended", none,
              ""},
             {"the same, and the script asks for the last regular bar", "UTC", "0800-1200", 480, 720, 1170, 3, true, "",
              "extended", Asks::last_regular_bar, ""},
             {"an extended chart whose session holds the whole day", "UTC", "0400-2000", 240, 1200, 1230, 3, false, "",
              "extended", last_bar, ""},
             {"a bar that reaches 20:00, and the script asks for the last one", "UTC", "0800-1200", 480, 720, 1170, 3,
              true, "", "", last_bar, alone},
             {"an early bar, and the script asks for the first one", "UTC", "0800-1200", 480, 720, 450, 3, true, "", "",
              Asks::first_bar, alone},
             {"prints at the close, and the script asks for the last bar", "UTC", "0800-1200", 480, 720, 720, 3, 3, "",
              "", last_bar, ""},
         }) {
        constexpr std::int64_t minute = 60'000, day = 1440 * minute, half_hour = 30 * minute;
        constexpr std::int64_t monday = 1'893'974'400'000;  // 7 January 2030
        std::vector<Bar> tape;
        std::vector<std::int64_t> ends;
        std::size_t known = 0;  // all dates but the last, which a live run gets bar by bar
        for (int date = 0; date < row.dates; ++date) {
            if (date + 1 == row.dates) known = tape.size();
            const bool shown = date + row.shown >= row.dates;
            const auto midnight = monday + (date / 5 * 7 + date % 5) * day;
            const auto add = [&](int at) {
                tape.push_back({100, 101, 99, 100, 1, midnight + at * minute});
                ends.push_back(tape.back().timestamp + half_hour);
            };
            if (shown && row.beside < row.opens) add(row.beside);
            for (int at = row.opens; at < row.closes; at += 30) add(at);
            if (shown && row.beside >= row.closes) add(row.beside);
        }
        const int count = static_cast<int>(tape.size());
        for (const bool live : {false, true}) {
            Host host;
            host.asks = row.asks;
            const bool another = host.asks_for_another();
            if (live && another) continue;  // a live run takes no bars of another symbol
            host.set_syminfo_timezone(row.zone);
            host.set_syminfo_session(row.hours);
            if (row.step) host.set_syminfo_mintick(0.01);
            host.set_syminfo_pointvalue(1);
            require(host.set_syminfo_string("currency", "USD")
                        && (!*row.told || host.set_syminfo_string("extended_hours", row.told))
                        && (!*row.kind || host.set_syminfo_string("session_kind", row.kind))
                        && (!another
                            || (host.set_symbol_facts("B", "timezone", row.zone)
                                && host.set_symbol_facts("B", "session", row.hours)
                                && (row.asks != Asks::last_bar_of_another
                                    || host.set_symbol_facts("B", "session_kind", "extended"))
                                && host.set_symbol_feed("B", "30", tape.data(), ends.data(), count))),
                    std::string(row.name) + ": a setting was refused");
            const auto compare = [&](const char* when, const std::string& wanted) {
                const std::string text = strategy_get_run_warnings(host.handle());
                const std::string code = R"("code":"symbol_facts_by_default")";
                const auto first = text.find(code);
                const bool silent = first == std::string::npos;
                const bool once = !silent && text.find(code, first + 1) == std::string::npos;
                if (wanted.empty() ? silent : once && text.find(wanted) != std::string::npos) return;
                wrong += std::string("\n  ") + row.name + when + ": expected "
                    + (wanted.empty() ? "no such warning" : wanted) + ", got " + text;
            };
            const std::string at_start = row.step ? "" : warning(R"({"mintick":0.01})");
            const std::string wanted = *row.facts ? warning(row.facts, true) : at_start;
            if (live) {
                require(host.stream_begin(tape.data(), static_cast<int>(known), "30", "30"), host.last_error());
                compare(", live, ahead of the last date", row.on_each_date ? wanted : at_start);
                for (auto i = known; i < tape.size(); ++i)
                    require(host.stream_push_bar(tape[i]), std::string(row.name) + ": " + host.last_error());
                compare(", live", wanted);
                require(host.stream_end(), host.last_error());
                continue;
            }
            for (const char* run : {", first run", ", second run"}) {
                host.run(tape.data(), count, "30", "30");
                require(host.last_run_status() == 0, std::string(row.name) + ": " + host.last_error());
                compare(run, wanted);
            }
        }
    }
    require(wrong.empty(), "the hours of early and late trading are not named right:" + wrong);
}
} // namespace

int main() {
    defaults_and_explicit_values();
    same_handle();
    whole_record();
    price_steps();
    live();
    hours_of_early_and_late_trading();
}
