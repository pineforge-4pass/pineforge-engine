#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A Friday is off and trades all the same, for the Monday behind it. The run is told this Monday's own hours, and they
// begin on the Friday: 0900F3-1900F3,0800-2351. An ordinary day opens at 08:00 there. So Monday's row holds everything
// from Friday 09:00 on, and "a bar of days, weeks or months carries the opening of its first day with trading by
// session and lists" (docs/pages/streaming.md). A chart of two days that begins with this Monday opens on Friday at
// 09:00, and none of its bars ends later than its last day. "With lookahead off, a chart bar sees the last period that
// has ended by the chart bar's end" (docs/pages/mtf.md). A live run knows with Monday's row that three days are over,
// though Monday's own part opens behind the Friday.
//
// A finished run and a live one show the same. The rows are days, stamped where they open or at the midnight of their
// date. In one of the two markets a Monday also has its Saturday and its Sunday. The hours, the dates and the prices
// are made up: each trading day has its number of the year for a price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// A date is a day of January 2029, whose first one is a Monday. The clocks are those of UTC.
constexpr Stamp before_january = native_calendar::native_civil_days(2028, 12, 31);
constexpr Stamp at(int date, int minute) { return ((before_january + date) * 1440 + minute) * 60'000; }
constexpr int weekday(int date) { return (date + 6) % 7; }  // 0 is a Monday
constexpr int friday = 26, monday = 29, last = 40;

std::string when(Stamp time) {
    if (time <= 0) return "none";
    const auto minutes = static_cast<int>((time - at(0, 0)) / 60'000);
    return "January " + std::to_string(minutes / 1440) + ' ' + std::to_string(100 + minutes / 60 % 24).substr(1) + ':'
        + std::to_string(100 + minutes % 60).substr(1);
}

struct Market {
    const char *hours, *told;
    bool weekend;  // whether a Monday opens on its Saturday, at 09:00
};
constexpr Market markets[]{
    {"0800-2351:23456", "0900F3-1900F3,0800-2351", false},
    {"0800-2351:3456|0900F2-1900F2,0900F1-1900F1,0800-2351:2", "0900F3-1900F3,0900F2-1900F2,0900F1-1900F1,0800-2351",
     true}};
constexpr int asked[]{1, 2, 3};  // the days of each request

struct Scene {
    const Market& market;
    int off;  // so many days are off at the beginning of the year, and Monday has another place among the days then
    bool at_midnight;  // the stamps of the rows
    bool listed;       // the run also has the list of all trading days
    int chart;         // the days of a bar

    std::string name() const {
        return std::string("[") + market.hours + ", " + std::to_string(off) + " days off ahead, rows at "
            + (at_midnight ? "midnight" : "the opening") + (listed ? ", with the list" : "") + ", a chart of "
            + std::to_string(chart) + "D]";
    }
    std::vector<int> dates() const {
        std::vector<int> all;
        for (int date = 1 + off; date <= last; ++date)
            if (weekday(date) < 5 && date != friday) all.push_back(date);
        return all;
    }
    Stamp opens(int date) const {
        if (date == monday) return at(friday, 540);
        return market.weekend && weekday(date) == 0 ? at(date - 2, 540) : at(date, 480);
    }
    static Stamp closes(int date) { return at(date, 1431); }
    Stamp stamp(int date) const { return at_midnight ? at(date, 0) : opens(date); }
};

// What the script reads on a chart bar: where it opens, its price, where it closes, and the price of each request.
struct Read {
    Stamp opens;
    double price;
    Stamp closes;
    std::array<double, std::size(asked)> shown;
    bool operator==(const Read& other) const {
        return opens == other.opens && price == other.price && closes == other.closes && shown == other.shown;
    }
};
std::string text(const Read& read) {
    std::string all = when(read.opens) + " to " + when(read.closes) + ", price "
        + std::to_string(static_cast<int>(read.price)) + ", requests";
    for (const double price : read.shown) all += ' ' + std::to_string(static_cast<int>(price));
    return all;
}

struct Script final : source::PineStrategyHost {
    bool ready = false;
    std::vector<Read> reads;

    explicit Script(const Scene& scene) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.market.hours);
        ready = add_session_holiday(20290100 + friday) && add_session_correction(20290100 + monday, scene.market.told);
        for (int date = 1; date <= scene.off; ++date) ready = add_session_holiday(20290100 + date) && ready;
        if (!scene.listed) return;
        std::vector<SessionDates::value_type> days;
        for (const int date : scene.dates()) days.emplace_back(scene.opens(date), Scene::closes(date));
        ready = set_symbol_calendar(days) && ready;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), std::to_string(asked[i]) + 'D', input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.timestamp, bar.close, time_close(), shown_}); }

    std::array<double, std::size(asked)> shown_{};
};

// By the days alone. The first day of the year begins the first bar of each length.
std::vector<Read> by_hand(const Scene& scene) {
    const auto dates = scene.dates();
    const auto size = static_cast<std::size_t>(scene.chart);
    std::vector<Read> bars;
    for (auto end = size; end <= dates.size(); end += size) {  // so many days are over with this bar
        Read read{scene.opens(dates[end - size]), static_cast<double>(end), Scene::closes(dates[end - 1]), {}};
        for (std::size_t i = 0; i < std::size(asked); ++i)
            read.shown[i] = static_cast<double>(static_cast<int>(end) / asked[i] * asked[i]);
        bars.push_back(read);
    }
    return bars;
}

// The live rows begin `ahead` days in front of the Monday, or with the first date behind that. Below 0: a finished run.
bool check(const Scene& scene, int ahead) {
    const bool live = ahead >= 0;
    const auto dates = scene.dates();
    std::vector<Bar> rows;
    for (const int date : dates) {
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, scene.stamp(date)});
    }
    const std::string chart = std::to_string(scene.chart) + 'D';
    const std::string name = scene.name() + (live ? " live from " + std::to_string(monday - ahead) : " finished");
    Script script(scene);
    if (!script.ready) {
        std::cerr << "FAIL " << name << ": the run doesn't take its dates\n";
        return false;
    }
    if (live) {
        const auto from = std::lower_bound(dates.begin(), dates.end(), monday - ahead) - dates.begin();
        auto taken = static_cast<std::size_t>(from);
        if (script.stream_begin(rows.data(), static_cast<int>(taken), "1D", chart))
            while (taken < rows.size() && script.stream_push_bar(rows[taken])) ++taken;
    } else {
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    }
    const auto wanted = by_hand(scene);
    auto got = script.reads;
    // The rows can end inside a bar. A finished run shows that one as well.
    if (!live && got.size() == wanted.size() + 1) got.pop_back();
    if (script.last_error().empty() && got == wanted) return true;
    std::cerr << "FAIL " << name << ": expected " << wanted.size() << " bars, got " << got.size();
    if (!script.last_error().empty()) std::cerr << ", '" << script.last_error() << '\'';
    for (std::size_t i = 0; i < std::min(got.size(), wanted.size()); ++i)
        if (!(got[i] == wanted[i])) std::cerr << "; expected " << text(wanted[i]) << ", got " << text(got[i]);
    std::cerr << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const int off : {0, 1, 2})
            for (const bool at_midnight : {false, true})
                for (const bool listed : {false, true})
                    for (const int chart : {2, 3})
                        for (const int ahead : {-1, 7, 4, 0})
                            ok &= check({market, off, at_midnight, listed, chart}, ahead);
    return ok ? 0 : 1;
}
