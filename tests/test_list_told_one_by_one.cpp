#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A C++ host hands a run the list of all trading days whole. A C host names its days one by one
// (docs/pages/live-surface.md), and a file with sorted names has them in no order of days. The list is the same, so the
// run is the same, also where the days of a file go by that list: on a chart of these days beside a feed of half hours,
// whether they are stamped at midnight or at the last close in front of them. Each file here is run in all three ways,
// the last one with one limit for all stores, and every chart bar shows the same prices, times and requests. The dates
// and the prices are made up: the half hours count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Bogota is five hours behind UTC all year.
constexpr const char* zone = "America/Bogota";
constexpr Stamp minute = 60'000;
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + 300 + minutes) * minute; }
constexpr Stamp first = native_calendar::native_civil_days(2030, 1, 7), last = first + 81;  // a Monday and a Friday
constexpr Stamp off = native_calendar::native_civil_days(2030, 1, 31);  // a Thursday that isn't on the list

struct Part {
    int from, until;  // in minutes from the midnight of a day's own date
};
struct Market {
    const char* hours;
    std::vector<Part> parts;
};
// The hours put the night of a Monday on Friday's evening. It trades on Sunday's, and the list says so.
const Market with_a_night{"1900-0745,0830-1320:23456", {{-300, 465}, {510, 800}}};
const Market a_share{"0930-1600", {{570, 960}}};

struct File {
    std::string name;
    const Market& market;
    bool at_the_last_close;   // else the days are stamped at their midnight
    Stamp finer_from;         // the date with which the feed of half hours begins
    std::vector<std::string> asked;
    int weeks_before;         // that the list names although they are over when the file begins
};

// The days of the file, the half hours beside them and the list.
struct Data {
    std::vector<Bar> days, half_hours;
    std::vector<SessionDates::value_type> list;
};
Data data_of(const File& file) {
    Data data;
    const auto& parts = file.market.parts;
    for (Stamp date = first - 7 * file.weeks_before; date < first; ++date)
        if ((first - 1 - date) % 7 > 1)  // no Sunday and no Saturday
            data.list.emplace_back(at(date, parts.front().from), at(date, parts.back().until));
    double rows = 0;
    Stamp closed = at(first - 3, parts.back().until);  // the last close in front of a day
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4 || date == off) continue;
        const double opens = rows + 1;
        for (const Part& part : parts)
            for (int from = part.from; from < part.until; from += 30) {
                ++rows;
                if (date >= file.finer_from) data.half_hours.push_back({rows, rows, rows, rows, 1, at(date, from)});
            }
        data.days.push_back({opens, rows, opens, rows, 1, file.at_the_last_close ? closed : at(date, 0)});
        closed = at(date, parts.back().until);
        data.list.emplace_back(at(date, parts.front().from), closed);
    }
    return data;
}

constexpr const char* own[]{"time", "time_close", "open", "close", "volume"};
constexpr std::size_t own_values = std::size(own);

struct Script final : source::PineStrategyHost {
    const std::vector<std::string> asked;
    std::vector<std::vector<double>> reads;

    explicit Script(const File& file) : asked(file.asked), now_(4 * file.asked.size()) {
        set_syminfo_timezone(zone);
        set_syminfo_session(file.market.hours);
    }

private:
    // Each timeframe without lookahead and with it.
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < 2 * asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i / 2], input_tf_, i % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (!complete && place % 2 == 0) return;
        now_[2 * place] = static_cast<double>(bar.timestamp);
        now_[2 * place + 1] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        std::vector<double> read{static_cast<double>(bar.timestamp), static_cast<double>(chart_time_close()),
                                 bar.open, bar.close, bar.volume};
        read.insert(read.end(), now_.begin(), now_.end());
        reads.push_back(std::move(read));
    }

    std::vector<double> now_;
};

std::string name_of(const Script& script, std::size_t value) {
    if (value < own_values) return own[value];
    value -= own_values;
    return (value % 2 ? "the close of \"" : "the time of \"") + script.asked[value / 4] + '"'
        + (value / 2 % 2 ? " with lookahead" : "");
}

enum class Told { at_once, one_by_one, sorted_by_name_under_a_limit };
constexpr const char* words[]{"at once", "one by one", "sorted by name, under a limit"};

bool run(Script& script, const File& file, const Data& data, Told way) {
    bool told = true;
    if (way != Told::at_once) {
        std::vector<std::pair<std::string, double>> names{{"symbol_calendar_days", data.list.size()}};
        for (std::size_t i = 0; i < data.list.size(); ++i) {
            const auto day = std::to_string(i);
            names.emplace_back("symbol_calendar_open:" + day, data.list[i].first);
            names.emplace_back("symbol_calendar_close:" + day, data.list[i].second);
        }
        if (way == Told::sorted_by_name_under_a_limit) {
            std::sort(names.begin(), names.end());
            const pf_cache_policy_entry_v1 entry{PF_CACHE_KIND_TOTAL_MEMORY, 0, 64 << 20};
            const pf_cache_policy_v1 policy{sizeof policy, 1, 1, &entry, {}};
            told = !strategy_set_cache_policy_v1(static_cast<BacktestEngine*>(&script), &policy);
        }
        // The host keeps the days in memory until it runs, however many they are and in whichever order they come. So
        // it needs no folder for files as long.
        const char* const set = std::getenv("TMPDIR");
        const std::string folder = set ? set : "";
        ::setenv("TMPDIR", "/no/such/folder", 1);
        try {
            for (const auto& [name, value] : names) script.set_syminfo_metadata(name, value);
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << file.name << ", while the days are told: " << error.what() << '\n';
            told = false;
        }
        if (set) ::setenv("TMPDIR", folder.c_str(), 1);
        else ::unsetenv("TMPDIR");
    } else {
        told = script.set_symbol_calendar(data.list);
    }
    told = told && script.set_aux_security_feed(data.half_hours.data(), static_cast<int>(data.half_hours.size()), "30");
    if (told) script.run(data.days.data(), static_cast<int>(data.days.size()), "1D", "1D");
    if (told && script.last_error().empty() && !script.reads.empty()) return true;
    std::cerr << "NOT COMPARED " << file.name << ", the days told " << words[static_cast<int>(way)]
              << ": " << script.reads.size() << " chart bars, '" << script.last_error() << "'\n";
    return false;
}

bool same_as_at_once(const File& file, const Data& data, const Script& whole, Told way) {
    Script single(file);
    if (!run(single, file, data, way)) return false;
    const auto place = file.name + ", the days told " + words[static_cast<int>(way)];
    if (whole.reads.size() != single.reads.size()) {
        std::cerr << "FAIL " << place << ": expected " << whole.reads.size() << " chart bars, got "
                  << single.reads.size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t value = 0; value < whole.reads.front().size(); ++value)
        for (std::size_t bar = 0; bar < whole.reads.size(); ++bar) {
            const double want = whole.reads[bar][value], got = single.reads[bar][value];
            if (want == got) continue;
            std::cerr << "FAIL " << place << ", chart bar " << bar + 1 << ", " << name_of(whole, value)
                      << ": expected " << std::to_string(want) << ", got " << std::to_string(got) << '\n';
            ok = false;
            break;
        }
    return ok;
}

bool same_in_every_way(const File& file) {
    const auto data = data_of(file);
    Script whole(file);
    if (!run(whole, file, data, Told::at_once)) return false;
    bool ok = same_as_at_once(file, data, whole, Told::one_by_one);
    ok &= same_as_at_once(file, data, whole, Told::sorted_by_name_under_a_limit);
    return ok;
}
}  // namespace

int main() {
    // The half hours of the second file begin behind the day off. So they don't show it, and the list alone does.
    const File files[]{
        {"days at midnight, with a night in front of them", with_a_night, false, first, {"60", "D", "W", "M"}, 0},
        {"days at the last close in front of them", a_share, true, off + 4, {"60", "D", "W", "M"}, 0},
        {"days at midnight, with five thousand listed ones in front of the file", a_share, false, first,
         {"60", "D", "W", "M"}, 1000},
    };
    bool ok = true;
    for (const File& file : files) ok &= same_in_every_way(file);
    return ok ? 0 : 1;
}
