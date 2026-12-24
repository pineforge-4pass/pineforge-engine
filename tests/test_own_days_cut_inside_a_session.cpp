#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The days of a run can be cut at the midnight of another place, inside the trading hours, as on a Friday at 13:00
// beside 1500-0500,0845-1345. The exchange's own week ends inside that day, at 13:45, and the next one can have the
// day's stamp. Then the run takes the first one as over with the day before, and a request without lookahead has its
// last price too early. The prices show it: neither does the week close with the day before, nor does the next one open
// with the day at its stamp, and the two lie nearer to each other. The run goes on and says so once:
// `days_cut_elsewhere` (docs/pages/report-schema.md), with the way to mend it.
//
// It says nothing where these are gone: days that open with the hours, and the exchange's own weeks with the stamps of
// their openings or cut with the days. Nor beside whole days that only have such a stamp, nor where a week has other
// prices than its days because another source made it, nor with lookahead.
//
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
// A Monday and a Friday. August and October begin with a Monday, and September in the middle of a week.
constexpr Stamp first = on(7, 4), last = on(10, 28);
constexpr Stamp whole_day = 1440;  // in minutes, as every time here
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr const char* zone = "Etc/GMT-8";
constexpr Stamp local(Stamp minutes) { return (minutes - 480) * 60'000; }

struct Market {
    const char* hours;
    int evening, night_ends, opens, closes;  // from the midnight of the date on which each part opens
    bool on_friday = false;                  // Monday's night opens on the evening of the last date that traded
    bool every_day = false;
};
constexpr Market night{"1500-0500,0845-1345:23456", 900, 1740, 525, 825, true};
constexpr Market an_hour_off{"1700-1600:23456", 1020, 2400, 960, 960}, no_gap{"1700-1700", 1020, 2460, 1020, 1020};
constexpr Market always{"24x7", 0, 0, 0, 1440, false, true};

// The exchange's own weeks and months on file, each with the stamp of the day that holds its first trade, or with that
// of its opening. `of_days`: with that day's stamp, too, but made of whole days from there on.
enum class File { none, at_its_day, at_opening, of_days };
struct Case {
    const char* name;
    const Market& market;
    int cut;                        // when each day begins
    std::vector<const char*> asks;
    const char* warned;             // the timeframe that the warning names, or empty for none
    File file = File::at_its_day;
    bool made = false;              // whether the script asks while it runs
    bool ahead = false;             // with lookahead
    std::optional<int> stamp = {};  // of whole days, from the midnight of their date
    double apart = 0;               // the prices on file from those of the days
};

struct Script final : source::PineStrategyHost {
    const Case& played;

    explicit Script(const Case& c) : played(c) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(c.market.hours);
    }

private:
    std::vector<source::PineRuntimeSecurityCursor> cursors_;
    std::uint64_t number_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !played.made && i < played.asks.size(); ++i)
            register_security_eval(static_cast<int>(i), std::string(played.asks[i]), input_tf_, played.ahead, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        if (!played.made) return;
        if (cursors_.empty())
            for (const char* const asked : played.asks)
                cursors_.push_back(make_runtime_security_cursor(std::string(asked), played.ahead, false, false, false));
        for (auto& cursor : cursors_) cursor.feed({bar, number_, number_ + 1}, [](const Bar&, bool) {}, [] {});
        ++number_;
    }
};

struct Piece {
    Stamp time, date;  // a quarter of an hour of trading, and the date for which it counts
};

bool check(const Case& c) {
    const auto& market = c.market;
    std::vector<Piece> pieces;
    for (Stamp date = first, before = first - 3; date <= last; ++date) {
        if (!market.every_day && weekday(date) > 4) continue;
        const Stamp evening = (market.on_friday ? before : date - 1) * whole_day, day = date * whole_day;
        const std::pair<Stamp, Stamp> parts[]{{evening + market.evening, evening + market.night_ends},
                                              {day + market.opens, day + market.closes}};
        for (const auto& [opens, closes] : parts)
            for (auto time = opens; time < closes; time += 15) pieces.push_back({time, date});
        before = date;
    }
    // The stamp of the day that holds a piece, and the last piece of that day.
    const auto day_of = [&](const Piece& piece) {
        return c.stamp ? piece.date * whole_day + *c.stamp : (piece.time - c.cut) / whole_day * whole_day + c.cut;
    };
    const auto last_of_day = [&](std::size_t at) {
        const auto day = day_of(pieces[at]);
        while (at + 1 < pieces.size() && day_of(pieces[at + 1]) == day) ++at;
        return at;
    };
    // The bars of the pieces that `name` calls alike. The k-th piece trades at k.
    const auto joined = [&](const auto& name, const auto& stamp, double apart) {
        std::vector<Bar> bars;
        for (std::size_t at = 0; at < pieces.size(); ++at) {
            const auto price = static_cast<double>(at + 1) + apart;
            if (!at || name(at) != name(at - 1))
                bars.push_back({price, price, price, price, 0, local(stamp(pieces[at]))});
            auto& bar = bars.back();
            bar.high = bar.close = price;
            ++bar.volume;
        }
        return bars;
    };
    const auto longer = [&](char unit) {
        return joined([&, unit](std::size_t at) -> Stamp {
            const auto date = pieces[c.file == File::of_days ? last_of_day(at) : at].date;
            return unit == 'W' ? date - weekday(date) : native_calendar::native_civil_date(date).month;
        }, [&](const Piece& piece) { return c.file == File::at_opening ? piece.time : day_of(piece); }, c.apart);
    };
    const auto days = joined([&](std::size_t at) { return day_of(pieces[at]); }, day_of, 0);

    Script script(c);
    const auto hand_in = [&](const char* timeframe, const std::vector<Bar>& bars) {
        script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    if (c.file != File::none) {
        hand_in("W", longer('W'));
        hand_in("M", longer('M'));
    }
    script.run(days.data(), static_cast<int>(days.size()), "1D", "1D");
    const auto warnings = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string told;  // the code has other words, too, for a file that is cut elsewhere itself
    for (const auto& warning : warnings.items)
        if (const auto words = warning.dump(); warning.at("code").text() == "days_cut_elsewhere"
            && words.find("The days of this run begin at") != words.npos) told += words;
    const auto clock = [](int minutes) {
        const auto two = [](int number) { return (number < 10 ? "0" : "") + std::to_string(number); };
        return two(minutes / 60 % 24) + ':' + two(minutes % 60);
    };
    const std::string cut_at = clock(c.cut + 1440 - 480) + " UTC", of = c.warned;
    const std::string unit = of == "W" ? "week" : "month";
    const auto hint = "These results can't be trusted. The days of this run begin at " + cut_at + ", inside the trading"
          " hours, and the exchange's file of " + unit + "s has bars that end behind that, with the close at "
        + clock(market.closes) + ". The run takes such a " + unit + " as over with the day before, so the script could"
          " see its last price too early. Hand in days, weeks and months that begin where the hours open, at "
        + clock(market.evening) + " in " + zone + '.';
    const auto want = of.empty() ? of : R"({"args":{"cut_at":")" + cut_at + R"(","hint":")" + hint + R"(","session":")"
        + market.hours + R"(","timeframe":")" + of + R"("},"code":"days_cut_elsewhere"})";
    if (script.last_error().empty() && told == want) return true;
    std::cerr << "FAIL [" << market.hours << ", " << c.name << "] expected '" << want << "', got '" << told
              << "' and the error '" << script.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    const Case cases[]{
        {"cut at 13:00", night, 780, {"W"}, "W"},
        {"cut at 13:00, months, asked while it runs", night, 780, {"M"}, "M", File::at_its_day, true},
        {"cut at 05:00, between the night and the day", night, 300, {"W"}, "W"},
        {"cut at 07:00, between the night and the day", night, 420, {"M"}, "M"},
        {"cut at 15:00, an hour ahead of the close", an_hour_off, 900, {"M"}, "M"},
        {"cut at 23:00", an_hour_off, 1380, {"M"}, "M"},
        {"cut at 16:00, an hour ahead of the close", no_gap, 960, {"M"}, "M"},
        {"cut at 18:00, an hour behind the opening", no_gap, 1080, {"M"}, "M"},
        {"cut at 16:00", always, 960, {"W"}, "W"},
        // Nothing shows too early here.
        {"cut at 13:00, with lookahead", night, 780, {"W", "M"}, "", File::at_its_day, false, true},
        {"cut at 13:00, no week is asked for", night, 780, {"D"}, ""},
        {"cut at 13:00, no weeks on file", night, 780, {"W", "M"}, "", File::none},
        {"cut at 13:00, weeks stamped where they open", night, 780, {"W", "M"}, "", File::at_opening},
        {"cut at 13:00, weeks and months of these days", night, 780, {"W", "M"}, "", File::of_days},
        {"the same from another source", night, 780, {"W", "M"}, "", File::of_days, false, false, {}, 0.25},
        {"cut at 15:00, where the hours open", night, 900, {"W", "M"}, ""},
        {"cut at 23:00, no week ends inside a day", an_hour_off, 1380, {"W"}, ""},
        {"whole days stamped a date ahead", night, 0, {"W", "M"}, "", File::at_its_day, false, false, -660},
        {"the same beside another source", night, 0, {"W", "M"}, "", File::at_its_day, false, false, -660, 0.25},
    };
    bool ok = true;
    for (const Case& c : cases) ok &= check(c);
    return ok ? 0 : 1;
}
