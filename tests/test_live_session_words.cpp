#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, step = 15 * minute, day = 1440 * minute;
// Monday 26 March 2001, midnight UTC. The next Monday is 2 April.
constexpr Stamp monday = native_calendar::native_civil_days(2001, 3, 26) * day;

constexpr Stamp at(int date, int hour) { return monday + date * day + hour * 60 * minute; }

void append(std::vector<Bar>& bars, Stamp start, Stamp end) {
    for (auto time = start; time < end; time += step)
        bars.push_back({10, 10, 10, 10, 1, time});
}

// Both runs see the very same bars. At a pause the host says that nothing
// traded up to the next opening, without making a bar for the quiet time.
template<class Reader>
bool play(Reader& reader, const std::vector<Bar>& bars, std::size_t warmup, Stamp resume,
          const char* chart = "15") {
    bool ok = reader.set_syminfo_string("tickerid", "TEST:LIGHT");
    if (ok && warmup) {
        ok = reader.stream_begin(bars.data(), static_cast<int>(warmup), "15", chart);
        for (auto i = warmup; ok && i < bars.size(); ++i) {
            if (bars[i].timestamp == resume) ok = reader.stream_advance_time(resume);
            if (ok) ok = reader.stream_push_bar(bars[i]);
        }
        ok = ok && reader.stream_end(false);
    } else if (ok) {
        reader.run(bars.data(), static_cast<int>(bars.size()), "15", chart);
        ok = !reader.last_run_status();
    }
    const auto& rows = reader.rows;
    const char* mode = warmup ? "live" : "history";
    if (!ok || !reader.last_error().empty() || rows.empty() || rows.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << mode << ": expected " << bars.size()
                  << " confirmed bars without an error, got " << rows.size() << ", '"
                  << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].time == bars[i].timestamp) continue;
        std::cerr << "NOT COMPARED " << mode << " bar " << i << ": expected "
                  << bars[i].timestamp << ", got " << rows[i].time << '\n';
        return false;
    }
    return true;
}

struct Words : source::PineStrategyHost {
    Words() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1600");
    }
    // Whether the bar at hand is the first and the last one, then both for the regular hours. Then
    // the opening of the bar before it, as time("", 1) names it.
    std::string words(const Bar& bar) {
        std::string text;
        for (bool flag : {bool(session_isfirstbar_), bool(session_islastbar_),
                          bool(session_isfirstbar_regular_), bool(session_islastbar_regular_)})
            text += flag ? '1' : '0';
        return words(text, pine_time_offset(bar.timestamp, 1, "", "", "", 0, false));
    }
    static std::string words(const std::string& flags, Stamp before) {
        return flags + " behind " + std::to_string(before);
    }
};

constexpr const char* frames[]{"15", "60"};

struct Requests final : Words {
    struct Reading {
        Stamp open = 0;
        std::string words;
    };
    struct Row {
        Stamp time;
        std::array<Reading, 5> shown;  // two registered requests, two made at run time, the chart
    };
    std::vector<Row> rows;
    std::array<Reading, 5> shown{};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, 2> cursors;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int i = 0; i < 2; ++i)
            register_security_eval(i, frames[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[id] = {bar.timestamp, words(bar)};
    }
    void on_source_bar(const Bar& bar) override {
        const auto index = static_cast<std::uint64_t>(rows.size());
        for (int i = 0; i < 2; ++i) {
            auto& cursor = cursors[i];
            if (!cursor) cursor.emplace(make_runtime_security_cursor(frames[i], false, false, false));
            cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
                source::PineRuntimeSecurityScope scope(*this, *cursor);
                evaluate_security(i + 2, requested, complete);
            }, [] {});
        }
        shown[4] = {bar.timestamp, words(bar)};
        rows.push_back({bar.timestamp, shown});
    }
};

bool late_open() {
    std::vector<Bar> bars;
    for (int date = 0; date < 3; ++date) append(bars, at(date, 9), at(date, 16));
    const auto warmup = bars.size();
    const auto late = at(3, 11);
    append(bars, late, at(3, 16));
    append(bars, at(4, 9), at(4, 16));

    Requests history, live;
    if (!play(history, bars, 0, late) || !play(live, bars, warmup, late)) return false;
    bool ok = true;
    for (std::size_t site = 0; site < history.shown.size(); ++site) {
        const char* kind = site < 2 ? "registered" : site < 4 ? "runtime" : "chart";
        // All of them start at 11:00, behind the last bar of the day before. Without lookahead
        // the hourly bar first appears at the close of its fourth quarter hour.
        const auto first = warmup + (site % 2 ? 3 : 0);
        const auto opens = Words::words("1010", at(2, 16) - (site % 2 ? 4 * step : step));
        for (std::size_t i = 0; i < bars.size(); ++i) {
            const auto& want = history.rows[i].shown[site];
            const auto& got = live.rows[i].shown[site];
            if (want.open != got.open || (i == first && want.open != late)) {
                std::cerr << "NOT COMPARED " << kind << ' ' << frames[site % 2] << " at "
                          << bars[i].timestamp << ": history open " << want.open << ", live " << got.open
                          << ", expected " << (i == first ? late : want.open) << '\n';
                return false;
            }
            // The first print opens both sessions and ends neither.
            if (want.words == got.words && (i != first || want.words == opens)) continue;
            std::cerr << "FAIL " << kind << ' ' << frames[site % 2] << " at " << bars[i].timestamp
                      << ": first/last, regular first/last and the bar before, history " << want.words
                      << ", live " << got.words << (i == first ? ", expected " + opens : "") << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// request.security_lower_tf. The elements of a chart bar come one after the other, once it is over.
struct Elements final : Words {
    struct Row {
        Stamp time;
        std::string words;
    };
    std::vector<Row> rows;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, "15", input_tf_);
    }
    void evaluate_security(int, const Bar& bar, bool) override { rows.push_back({bar.timestamp, words(bar)}); }
    void on_source_bar(const Bar&) override {}
};

// Two weeks on a weekly chart, the second one live. Its Tuesday begins at 11:00, inside a chart bar.
bool late_element() {
    std::vector<Bar> bars;
    const auto late = at(8, 11);
    std::size_t warmup = 0;
    for (int date = 0; date < 12; ++date) {
        if (date == 7) warmup = bars.size();
        if (date % 7 < 5) append(bars, date == 8 ? late : at(date, 9), at(date, 16));
    }

    Elements history, live;
    if (!play(history, bars, 0, late, "W") || !play(live, bars, warmup, late, "W")) return false;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto time = bars[i].timestamp;
        const bool first = time == late || time % day == at(0, 9) % day;
        const bool last = (time + step) % day == at(0, 16) % day;
        const auto want = Words::words(first ? "1010" : last ? "0101" : "0000",
                                       i ? bars[i - 1].timestamp : na<Stamp>());
        const auto &before = history.rows[i].words, &got = live.rows[i].words;
        if (before == want && got == want) continue;
        std::cerr << "FAIL element " << time << " on a weekly chart: first/last, regular first/last and the "
                  << "bar before, history " << before << ", live " << got << ", expected " << want << '\n';
        return false;
    }
    return true;
}

struct Nights final : source::PineStrategyHost {
    struct Row {
        Stamp time, date;
        bool first;
        std::array<Stamp, 3> opens{}, closes{};
        std::array<bool, 3> changes{};
    };
    std::vector<Row> rows;

    Nights() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1800-1700");
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        Row row{time, pine_time_tradingday_calendar(time), session_isfirstbar_};
        constexpr const char* periods[]{"D", "W", "M"};
        for (std::size_t i = 0; i < row.opens.size(); ++i) {
            row.opens[i] = pine_time(time, periods[i], "", "", session_timeframe(), tz, hours);
            row.closes[i] = pine_time_close(time, periods[i], "", "", session_timeframe(), tz, hours);
            row.changes[i] = !rows.empty() && tf_change(rows.back().time, time, periods[i], tz, hours);
        }
        rows.push_back(row);
    }
};

bool listed_day_off() {
    std::vector<Bar> bars;
    for (int date = 1; date <= 3; ++date) append(bars, at(date - 1, 18), at(date, 17));
    const auto warmup = bars.size();
    // Thursday evening trades but Friday's day part never comes.
    const auto evening = at(3, 18);
    append(bars, evening, at(4, 0));
    const auto end = bars.size();
    const auto resume = at(6, 18);
    append(bars, resume, at(7, 17));

    Nights history, live;
    const bool batch_listed = history.add_session_holiday(20010330);
    const bool live_listed = live.add_session_holiday(20010330);
    if (!batch_listed || !live_listed) {
        std::cerr << "NOT COMPARED: expected both to accept Friday off, got history "
                  << batch_listed << ", live " << live_listed << '\n';
        return false;
    }
    if (!play(history, bars, 0, resume) || !play(live, bars, warmup, resume)) return false;
    // Monday is the next trading date and starts both a week and a month.
    // Its first trade is Thursday's 18:00 bar.
    for (auto i = warmup; i < end; ++i) {
        const auto& want = history.rows[i];
        const auto& got = live.rows[i];
        const bool first = i == warmup;
        if (want.date != at(7, 0) || got.date != want.date || want.first != first || got.first != first) {
            std::cerr << "FAIL evening " << want.time << ": expected date/first " << at(7, 0) << '/'
                      << first << ", history " << want.date << '/' << want.first << ", live "
                      << got.date << '/' << got.first << '\n';
            return false;
        }
        for (std::size_t k = 0; k < want.opens.size(); ++k) {
            if (want.changes[k] == first && got.changes[k] == first
                && want.opens[k] == got.opens[k] && want.closes[k] == got.closes[k]
                && want.opens[k] <= evening && want.closes[k] > evening) continue;
            std::cerr << "FAIL evening " << want.time << ' ' << "DWM"[k]
                      << ": expected matching open/close and change " << first << ", history "
                      << want.opens[k] << '/' << want.closes[k] << '/' << want.changes[k] << ", live "
                      << got.opens[k] << '/' << got.closes[k] << '/' << got.changes[k] << '\n';
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    bool ok = late_open();
    ok &= late_element();
    ok &= listed_day_off();
    return ok ? 0 : 1;
}
