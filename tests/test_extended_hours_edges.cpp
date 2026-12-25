#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

// Early trading begins and late trading ends with the extended hours that the host names,
// for the chart and for a requested symbol, as docs/pages/mtf.md says. So the first and the
// last bar of the day lie there too. Without such hours all of a date beside the regular ones
// counts, as tests/test_last_bar_flag_schedule.cpp shows. The hours, dates and prices are made up.
// The chart has the regular hours, so its early and late bars lie outside them. They last as
// long as their timeframe says: each shows the requested symbol's bar of the same time.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day = 1440 * minute, step = 15 * minute;

// January 2030: the 1st is a Tuesday.
constexpr Stamp at(int date, int clock) {
    return 1'893'456'000'000 + (date - 1) * day + (clock / 100 * 60 + clock % 100) * minute;
}

// The bars of a date, from the opening of the first to the close of the last, and where its
// early trading begins and its late trading ends.
struct Day {
    int date, from, to, early, late;
};

struct Row {
    const char *hours, *extended;
    int opens, closes;  // the regular hours
    std::vector<Day> days;
    bool ends = true;  // whether the first and the last bar of the day are compared
};

const std::vector<Row> rows{
    // Bars outside the extended hours are neither early nor late ones.
    {"0930-1600", "0700-2200", 930, 1600, {{2, 400, 2300, 700, 2200}, {3, 400, 2300, 700, 2200}}},
    // Without late trading the last regular bar ends the day.
    {"0930-1600", "0400-1600", 930, 1600, {{2, 400, 1600, 400, 1600}, {3, 400, 1600, 400, 1600}}},
    // One date has shorter extended hours.
    {"0930-1600", "0400-2000#20300103/0400-1700#20300104/0400-2000", 930, 1600,
     {{2, 400, 2000, 400, 2000}, {3, 400, 1700, 400, 1700}, {4, 400, 2000, 400, 2000}}},
    // These open the evening before. An evening is no late trading of the date that ended. No
    // recording tells which bar begins such a day.
    {"0830-1515", "1700-1600", 830, 1515, {{2, 0, 2400, 0, 1600}, {3, 0, 2400, 0, 1600}}, false},
};

class Reader final : public source::PineStrategyHost {
public:
    // session.ispremarket, session.ispostmarket, session.isfirstbar, session.islastbar.
    struct Look {
        Stamp open;
        std::string flags;
    };
    std::vector<Look> chart, request;
    int apart = 0;  // chart bars at which the request stands at a bar of another time

    Reader(const char* hours, bool asks, bool lookahead) : asks_(asks), lookahead_(lookahead) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (asks_) register_security_eval(0, "TEST:B", "15", input_tf_, lookahead_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) read(request, bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override {
        read(chart, bar.timestamp);
        apart += asks_ && request.size() != chart.size();
    }

    void read(std::vector<Look>& looks, Stamp open) const {
        const auto &hours = syminfo_.session, &zone = syminfo_.timezone;
        std::string flags;
        for (const bool flag : {pine_session_ispremarket(hours, zone, open), pine_session_ispostmarket(hours, zone, open),
                                bool(session_isfirstbar_), bool(session_islastbar_)})
            flags += flag ? '1' : '0';
        looks.push_back({open, flags});
    }

    const bool asks_, lookahead_;
};

enum class Way { AtOnce, Lookahead, Live };

bool check(const Row& row, Way way) {
    const bool live = way == Way::Live;
    std::vector<Bar> bars;
    std::vector<Stamp> ends;
    std::vector<std::string> want;
    std::size_t known = 0;
    for (const auto& date : row.days) {
        const auto stamp = [&](int clock) { return at(date.date, clock); };
        for (auto open = stamp(date.from); open < stamp(date.to); open += step) {
            bars.push_back({10, 10, 10, 10, 1, open});
            ends.push_back(open + step);
            std::string flags;
            for (const bool flag : {stamp(date.early) <= open && open < stamp(row.opens),
                                    stamp(row.closes) <= open && open < stamp(date.late),
                                    open == stamp(date.early), open + step == stamp(date.late)})
                flags += flag ? '1' : '0';
            want.push_back(flags);
        }
        if (!known) known = bars.size();
    }

    // A live run takes no bars of another symbol.
    Reader host(row.hours, !live, way == Way::Lookahead);
    const auto count = static_cast<int>(bars.size());
    bool ready = host.set_syminfo_string("tickerid", "TEST:A") && host.set_syminfo_string("session_kind", "extended")
        && host.set_syminfo_string("extended_hours", row.extended);
    if (live) {
        ready = ready && host.stream_begin(bars.data(), static_cast<int>(known), "15", "15");
        for (auto i = known; ready && i < bars.size(); ++i) ready = host.stream_push_bar(bars[i]);
        ready = ready && host.stream_end(false);
    } else {
        ready = ready && host.set_symbol_facts("TEST:B", "timezone", "UTC")
            && host.set_symbol_facts("TEST:B", "session", row.hours)
            && host.set_symbol_facts("TEST:B", "session_kind", "extended")
            && host.set_symbol_facts("TEST:B", "extended_hours", row.extended)
            && host.set_symbol_feed("TEST:B", "15", bars.data(), ends.data(), count);
        if (ready) host.run(bars.data(), count, "15", "15");
        ready = ready && !host.last_run_status();
    }

    const auto say = [&](const char* what) -> std::ostream& {
        return std::cerr << what << " [" << row.hours << "; " << row.extended << "; "
                         << (live ? "live" : way == Way::Lookahead ? "with lookahead" : "all bars at once") << "]: ";
    };
    if (!ready || !host.last_error().empty() || host.chart.size() != bars.size()
        || (!live && host.request.size() != bars.size())) {
        say("NOT COMPARED") << "expected " << count << " bars without an error, got " << host.chart.size()
                            << " on the chart, " << host.request.size() << " in the request and '"
                            << host.last_error() << "'\n";
        return false;
    }
    const bool together = host.apart == 0;
    if (!together)
        say("FAIL") << "expected the requested bar of the same time on every chart bar, got another one on "
                    << host.apart << " of " << count << '\n';
    bool ok = together;
    const auto compare = [&](const char* who, const std::vector<Reader::Look>& looks) {
        const std::size_t digits = row.ends ? 4 : 2;
        for (std::size_t i = 0; i < looks.size(); ++i) {
            const auto got = looks[i].flags.substr(0, digits), wanted = want[i].substr(0, digits);
            if (looks[i].open == bars[i].timestamp && got == wanted) continue;
            const auto since = looks[i].open - at(1, 0);
            say("FAIL") << who << ", " << since / day + 1 << " January, " << since % day / minute / 60 * 100
                    + since % day / minute % 60 << ": expected " << wanted << ", got " << got << '\n';
            ok = false;
        }
    };
    compare("chart", host.chart);
    compare("request", host.request);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (const auto way : {Way::AtOnce, Way::Lookahead, Way::Live}) ok &= check(row, way);
    return ok ? 0 : 1;
}
