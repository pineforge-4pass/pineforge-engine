#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A stream takes daily bars that are stamped at midnight. With hours such as 1500-0500,0845-1345 Friday's
// night still trades at Saturday's midnight. That night belongs to Monday, so no bar is missing when
// Monday's comes behind Friday's. Midnight in UTC can lie in the evening of the day before, as in New York
// in winter beside 0400-2000: Saturday's is 19:00 on Friday. Each stamp speaks of its own date all the same,
// so no bar is missing there either. A trading day that is really missing is still "an in-session gap", and
// a day off that the run lists is none.
//
// Where the clocks change, the exchange's midnight comes an hour sooner or later behind the last one, and midnight
// in UTC moves into its evening or out of it. The stream takes these bars, too, also behind a day off that nobody has
// named, and shows its script on each of them what the finished run on the same bars shows: Monday's bar has made no
// trading day of the Sunday on which its stamp lies by the clock. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int day) { return native_calendar::native_civil_days(2030, 6, day); }
constexpr bool weekend(Stamp date) { return (date + 3) % 7 >= 5; }
constexpr int first = 3, last = 21;  // of June: a Monday, a Friday
constexpr int none = 0;

constexpr const char* asked[]{"1D", "2D", "3D", "1W"};

struct Script final : source::PineStrategyHost {
    int bars = 0;
    std::vector<std::array<double, std::size(asked)>> reads;  // behind each bar the last whole one of each request

    Script(const char* zone, const char* hours) {
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        ++bars;
        reads.push_back(shown_);
    }

private:
    std::array<double, std::size(asked)> shown_{};
};

struct Market {
    const char *hours, *zone;
    int midnight;  // of the date by the stamps, in hours of UTC
    Stamp stamp(int day) const { return (on(day) * 24 + midnight) * hour; }
};
// The first three trade at each of these midnights.
constexpr Market markets[]{{"1500-0500,0845-1345:23456", "Etc/GMT-8", -8},
                           {"2100-0230,0900-1500:23456", "Etc/GMT-8", -8},
                           {"0400-2000", "Etc/GMT+5", 0},
                           {"1500-0500,0845-1345", "Etc/GMT-8", -8},
                           {"0900-1500:23456", "Etc/GMT-8", -8}};
constexpr std::size_t trading_then = 3;

// The bar of June `missing` doesn't come. With `listed` the run knows that day as a day off.
bool check(const Market& market, int missing, bool listed) {
    std::vector<Bar> rows;
    int refused = none;  // the first bar behind a day that is missing
    for (int day = first; day <= last; ++day) {
        if (weekend(on(day)) || day == missing) continue;
        if (missing != none && !listed && refused == none && day > missing) refused = day;
        const double price = 100 + day;
        rows.push_back({price, price, price, price, 1, market.stamp(day)});
    }
    Script script(market.zone, market.hours);
    const std::string name = std::string(market.hours) + (missing == none ? std::string(", every day")
        : (listed ? ", listed as a day off: " : ", missing: ") + std::to_string(missing) + " June");
    if ((listed && !script.add_session_holiday(20300600 + missing))
        || !script.stream_begin(rows.data(), 3, "1D", "1D")) {
        std::cerr << "NOT COMPARED " << name << ": expected a stream, got '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t taken = 3;
    while (taken < rows.size() && script.stream_push_bar(rows[taken])) ++taken;
    const auto stamp_of = [&](std::size_t row) { return row < rows.size() ? rows[row].timestamp : 0; };
    const Stamp want = refused == none ? 0 : market.stamp(refused), got = stamp_of(taken);
    const std::string error = script.last_error();
    if (got == want && (error.find("in-session gap") != std::string::npos) == (refused != none)
        && script.bars == static_cast<int>(taken)) return true;
    std::cerr << "FAIL " << name << ": expected the first refused bar at " << want << " (0: none), got " << got
              << " behind " << script.bars << " bars, '" << error << "'\n";
    return false;
}

// The clocks change in the night to `sunday`, four weeks behind the first bar and four in front of the last one.
struct Change {
    const char *name, *zone, *hours;
    Stamp sunday;
    int before, behind;  // how many hours the exchange is ahead of UTC
    bool by_utc;         // the bars are stamped at midnight in UTC and not at the exchange's
    bool monday_off = false;  // the Monday behind the change has no bar, and nobody has told the run why
};
constexpr Stamp spring = native_calendar::native_civil_days(2024, 3, 10);
constexpr Stamp autumn = native_calendar::native_civil_days(2024, 11, 3);
constexpr Change changes[]{
    {"spring, midnight in New York", "America/New_York", "0930-1600", spring, -5, -4, false},
    {"autumn, midnight in New York", "America/New_York", "0930-1600", autumn, -4, -5, false},
    {"spring, midnight in Chicago inside its night", "America/Chicago", "1700-1600", spring, -6, -5, false},
    {"autumn, midnight in Chicago inside its night", "America/Chicago", "1700-1600", autumn, -5, -6, false},
    {"spring, midnight in UTC, in the winter in New York's evening", "America/New_York", "0400-2000", spring, -5, -4,
     true},
    {"autumn, midnight in UTC, in the winter in New York's evening", "America/New_York", "0400-2000", autumn, -4, -5,
     true},
    {"spring, midnight in New York, the Monday behind it is off", "America/New_York", "0930-1600", spring, -5, -4,
     false, true},
};
constexpr int warmup = 10;  // the live bars begin two weeks in front of the change

bool as_finished(const Change& change) {
    std::vector<Bar> rows;
    for (Stamp date = change.sunday - 27; date < change.sunday + 27; ++date) {
        if (weekend(date) || (change.monday_off && date == change.sunday + 1)) continue;
        const int ahead = change.by_utc ? 0 : date < change.sunday ? change.before : change.behind;
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, (date * 24 - ahead) * hour});
    }
    Script finished(change.zone, change.hours), live(change.zone, change.hours);
    finished.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    std::size_t taken = 0;
    if (live.stream_begin(rows.data(), warmup, "1D", "1D"))
        for (taken = warmup; taken < rows.size() && live.stream_push_bar(rows[taken]);) ++taken;
    if (taken != rows.size() || !finished.last_error().empty() || finished.reads.size() != rows.size()
        || live.reads.size() != rows.size()) {
        std::cerr << "FAIL [" << change.name << "] expected " << rows.size() << " bars in both runs, the finished one has "
                  << finished.reads.size() << ", '" << finished.last_error() << "', the live one " << live.reads.size()
                  << ", '" << live.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const Stamp friday = ((change.sunday - 2) * 24 - change.before) * hour;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const auto is = live.reads[row][i], want = i == 0 ? rows[row].close : finished.reads[row][i];
            // On the Friday the finished run alone knows that Monday has no bar and that several days end here.
            const bool unknown = change.monday_off && (i == 1 || i == 2) && rows[row].timestamp == friday;
            if (is == want || unknown) continue;
            std::cerr << "FAIL [" << change.name << "] \"" << asked[i] << "\" behind bar " << row << ": expected " << want
                      << ", the live run has " << is << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    constexpr int monday = 10, wednesday = 12, friday = 14;
    bool ok = true;
    for (const Market& market : markets) {
        ok &= check(market, none, false);
        for (const int day : {monday, friday}) ok &= check(market, day, true);
    }
    // Where the market trades at midnight a missing day shows.
    for (std::size_t i = 0; i < trading_then; ++i)
        for (const int day : {monday, wednesday, friday}) ok &= check(markets[i], day, false);
    for (const Change& change : changes) ok &= as_finished(change);
    return ok ? 0 : 1;
}
