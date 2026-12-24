#include <pineforge/native_calendar.hpp>
#include <pineforge/native_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A live run over dates that the run itself lists: days off, and days with hours
// of their own. A bar is missing only where the hours and the lists have one. An
// evening beside a day off has all of its bars or none. Trading on a day off is
// taken as it comes. The dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;

// January 2001 in UTC: the 8th and the 15th are Mondays.
constexpr Stamp at(int date, int hhmm, int month = 1) {
    return (native_calendar::native_civil_days(2001, month, date) * 1440 + hhmm / 100 * 60 + hhmm % 100) * minute;
}

// The first and the last bar of a stretch without a hole.
using Piece = std::pair<Stamp, Stamp>;

struct Row {
    const char* name;
    const char* hours;
    std::vector<int> off;                          // listed days off
    std::vector<std::pair<int, const char*>> own;  // dates with hours of their own
    // The first piece is history in every run.
    std::vector<Piece> pieces;
    // The bar after a missing one: the run refuses it, and a live run names the
    // first missing one.
    Stamp refused = 0;
    const char* missing = "";
    const char* timeframe = "15";
    const char* zone = "UTC";
    bool feed_labels = false;  // only a feed has such a label
};

// The later pieces are history as well, or arrive live, bar by bar.
struct Way {
    const char* name;
    bool live;
    NativeSlotLabelPolicy labels;
};

class Host final : public NativeStrategyHost {
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

NativeRunSpec spec_of(const Row& row, const Way& way) {
    NativeRunSpec spec;
    spec.identity = {"listed-day-off-stream", 1};
    spec.input_tf = row.timeframe;
    spec.script_tf = row.timeframe;
    spec.ticker = "LISTED";
    spec.tickerid = "TEST:LISTED";
    spec.type = "stock";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "a market with listed dates";
    spec.volumetype = "base";
    spec.timezone = row.zone;
    spec.session = row.hours;
    for (const int date : row.off) spec.session_holidays.push_back(20010100 + date);
    for (const auto& [date, hours] : row.own) spec.session_corrections.emplace_back(20010100 + date, hours);
    spec.initial_capital = 10000;
    spec.point_value = 1;
    spec.account_fx = 1;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0;
    spec.slot_label_policy = way.labels;
    return spec;
}

bool check(const Row& row, const Way& way) {
    const std::string timeframe = row.timeframe;
    const Stamp step = timeframe == "1D" ? day : timeframe == "1W" ? 7 * day : std::stoi(timeframe) * minute;
    std::vector<Bar> bars;
    std::size_t history = 0;
    for (const auto& [first, last] : row.pieces) {
        for (auto time = first; time <= last; time += step) bars.push_back({100, 100, 100, 100, 1, time});
        if (!history || !way.live) history = bars.size();
    }
    Host host;
    const bool begun = host.configure_native(spec_of(row, way)).status == NativeSetupStatus::Applied
        && host.stream_begin(bars.data(), static_cast<int>(history), timeframe, timeframe);
    auto taken = begun ? history : 0;
    while (begun && taken < bars.size() && host.stream_push_bar(bars[taken])) ++taken;

    const bool all = taken == bars.size();
    // A day or a week with the labels of the feed has words of its own.
    std::string words = step >= day && way.labels == NativeSlotLabelPolicy::FeedTolerant
        ? "off the input grid" : "in-session gap";
    if (way.live) words += std::string(": the first missing bar opens at ") + row.missing + " (UTC). ";
    const bool gap = host.last_error().find(words) != std::string::npos;
    // Refused history is refused as a whole: its text names the bar.
    const bool right = !row.refused ? all
        : gap && (way.live ? begun && !all && bars[taken].timestamp == row.refused : !begun);
    if (right) return true;
    std::cerr << "FAIL " << row.name << ", " << way.name << ": expected "
              << (row.refused ? "'" + words + "' before " + std::to_string(row.refused) : "every bar taken")
              << "; got " << taken << " of " << bars.size() << " bars, '" << host.last_error() << "'\n";
    return false;
}

// Hours of one window: 26 bars a day, the last one at 15:45.
constexpr char one[] = "0930-1600";
constexpr Piece whole(int date) { return {at(date, 930), at(date, 1545)}; }

// Hours with an evening and a day. An evening belongs to the next trading date.
constexpr char two[] = "1500-0500,0845-1345";
constexpr Piece evening(int date) { return {at(date, 1500), at(date + 1, 445)}; }
constexpr Piece morning(int date) { return {at(date, 845), at(date, 1330)}; }

std::vector<Row> closed_days() {
    return {
        {"a day off", one, {10}, {}, {whole(9), whole(11)}},
        {"a day off beside a weekend", one, {15}, {}, {whole(12), whole(16)}},
        {"two days off", one, {10, 11}, {}, {whole(9), whole(12)}},
        {"a day that closes early", one, {}, {{10, "0930-1300"}},
         {whole(9), {at(10, 930), at(10, 1245)}, whole(11)}},
        {"a day that closes early, then a day off", one, {11}, {{10, "0930-1300"}},
         {whole(9), {at(10, 930), at(10, 1245)}, whole(12)}},
        {"a day that opens late", one, {}, {{10, "1030-1600"}},
         {whole(9), {at(10, 1030), at(10, 1545)}, whole(11)}},
        {"a Monday that closes early", one, {}, {{15, "0930-1300"}},
         {whole(12), {at(15, 930), at(15, 1245)}, whole(16)}},
        {"a Monday that closes early, trading through the night", "1800-1700", {}, {{15, "1800-1300"}},
         {{at(11, 1800), at(12, 1645)}, {at(14, 1800), at(15, 1245)}, {at(15, 1800), at(16, 1645)}}},
        {"trading on a day off", one, {10}, {}, {whole(9), whole(10), whole(11)}},
        {"trading on a day off, with holes", one, {10}, {},
         {whole(9), {at(10, 1000), at(10, 1045)}, {at(10, 1200), at(10, 1245)}, whole(11)}},
        // A period is off when all of its dates are.
        {"a day off on a chart of days", one, {10}, {},
         {{at(8, 930), at(9, 930)}, {at(11, 930), at(12, 930)}}, 0, "", "1D"},
        {"a week off on a chart of weeks", one, {15, 16, 17, 18, 19}, {},
         {{at(8, 930), at(8, 930)}, {at(22, 930), at(22, 930)}}, 0, "", "1W"},
        // One daily bar holds the trading on a day off and the next date (docs/pages/timeframes.md).
        // It opens with the first trade: on the later one of two days off, or in the later part
        // of the hours.
        {"trading on a day off, on a chart of days", one, {10}, {},
         {{at(8, 930), at(9, 930)}, {at(10, 930), at(10, 930)}, {at(12, 930), at(12, 930)}}, 0, "", "1D"},
        {"trading on the later one of two days off, on a chart of days", one, {10, 11}, {},
         {{at(8, 930), at(9, 930)}, {at(11, 930), at(11, 930)}, {at(15, 930), at(15, 930)}}, 0, "", "1D"},
        {"trading in the later part of a day off, on a chart of days", two, {10}, {},
         {{at(8, 1500), at(8, 1500)}, {at(10, 845), at(10, 845)}, {at(11, 1500), at(11, 1500)}}, 0, "", "1D", "UTC",
         true},
        // On a chart of weeks the trading on a Friday off opens the week of the next Monday.
        {"trading on a Friday off, on a chart of weeks", one, {12}, {},
         {{at(8, 930), at(8, 930)}, {at(12, 930), at(12, 930)}, {at(22, 930), at(22, 930)}}, 0, "", "1W"},
    };
}

// What was a gap without a list stays one beside a list.
std::vector<Row> gaps() {
    const std::vector<std::pair<int, const char*>> early{{10, "0930-1300"}};
    return {
        {"a bar missing on an ordinary day", one, {10}, {},
         {whole(8), {at(9, 930), at(9, 1045)}, {at(9, 1115), at(9, 1545)}}, at(9, 1115), "2001-01-09 11:00"},
        {"an ordinary day missing before a day off", one, {10}, {}, {whole(8), whole(11)}, at(11, 930),
         "2001-01-09 09:30"},
        {"a bar missing inside a short day", one, {}, early,
         {whole(9), {at(10, 930), at(10, 1015)}, {at(10, 1045), at(10, 1245)}}, at(10, 1045), "2001-01-10 10:30"},
        {"the last bar of a short day missing", one, {}, early,
         {whole(9), {at(10, 930), at(10, 1230)}, whole(11)}, at(11, 930), "2001-01-10 12:45"},
        {"a day missing, nothing listed", one, {}, {}, {whole(9), whole(11)}, at(11, 930), "2001-01-10 09:30"},
        {"an ordinary day missing on a chart of days", one, {10}, {},
         {{at(8, 930), at(8, 930)}, {at(11, 930), at(11, 930)}}, at(11, 930), "2001-01-09 09:30", "1D"},
        {"a week with one trading date missing", one, {15, 16, 17, 18}, {},
         {{at(8, 930), at(8, 930)}, {at(22, 930), at(22, 930)}}, at(22, 930), "2001-01-15 09:30", "1W"},
        {"a week missing behind trading on a Friday off", one, {12}, {},
         {{at(8, 930), at(8, 930)}, {at(12, 930), at(12, 930)}, {at(29, 930), at(29, 930)}}, at(29, 930),
         "2001-01-22 09:30", "1W"},
    };
}

// The 10th is off. The evening before it opens on the 9th, its own on the 10th.
std::vector<Row> evenings() {
    return {
        {"the evening before a day off traded, its own did not", two, {10}, {},
         {morning(9), evening(9), morning(11)}},
        {"a day off's own evening traded, the one before it did not", two, {10}, {},
         {morning(9), evening(10), morning(11)}},
        {"both evenings of a day off traded", two, {10}, {}, {morning(9), evening(9), evening(10), morning(11)}},
        {"neither evening of a day off traded", two, {10}, {}, {morning(9), morning(11)}},
        {"a day off before a weekend", two, {12}, {}, {morning(11), morning(15)}},
        {"a day off after a weekend", two, {15}, {}, {morning(12), evening(12), morning(16)}},
        {"a part of the evening before a day off missing", two, {10}, {},
         {morning(9), {at(9, 1500), at(9, 2000)}, morning(11)}, at(11, 845), "2001-01-09 20:15"},
        {"a part of a day off's own evening missing", two, {10}, {},
         {morning(9), evening(9), {at(10, 2000), at(11, 445)}, morning(11)}, at(10, 2000), "2001-01-10 15:00"},
        {"an evening missing beside no day off", two, {10}, {}, {morning(8), morning(9)}, at(9, 845),
         "2001-01-08 15:00"},
    };
}

// The trading date after a day off can have its day alone: the day off's own
// evening is then closed by the lists. The evening before the day off traded.
std::vector<Row> next_day_alone() {
    return {
        {"a day off, then a day alone", two, {10}, {{11, "0845-1345"}}, {morning(9), evening(9), morning(11)}},
        {"Friday off, Monday's day alone", two, {12}, {{15, "0845-1345"}},
         {morning(11), evening(11), morning(15)}},
        {"Monday off, Tuesday's day alone", two, {15}, {{16, "0845-1345"}},
         {morning(12), evening(12), morning(16)}},
    };
}

// A date can also have its evening as hours of its own. That evening is due.
std::vector<Row> named_evenings() {
    const std::vector<std::pair<int, const char*>> around{{10, "1500-0500"}, {11, "0845-1345"}};
    return {
        {"an evening alone, then a day alone", two, {}, around, {morning(9), evening(9), morning(11)}},
        {"an evening alone, a day off, a day alone", two, {11}, {{10, "1500-0500"}, {12, "0845-1345"}},
         {morning(9), evening(9), morning(12)}},
        {"Friday's evening alone, then a day alone", two, {}, {{15, "1500-0500"}, {16, "0845-1345"}},
         {morning(12), evening(12), morning(16)}},
        {"the evening missing that is named", two, {}, around, {morning(9), morning(11)}, at(11, 845),
         "2001-01-09 15:00"},
    };
}

// Whole steps from the last bar don't lead to the next one, and yet none is missing: from
// 12:45 to 15:00 and from 4:00 to 8:45 in bars of an hour, and in bars of four hours over
// the weekend in which New York moves its clocks forward.
std::vector<Row> uneven_steps() {
    return {
        {"an evening and a day in bars of an hour", two, {}, {},
         {{at(9, 845), at(9, 1245)}, {at(9, 1500), at(10, 400)}, {at(10, 845), at(10, 1245)}}, 0, "", "60"},
        {"bars of four hours over a change of the clocks", one, {}, {},
         {{at(30, 1430, 3), at(30, 1830, 3)}, {at(2, 1330, 4), at(2, 1730, 4)}}, 0, "", "240", "America/New_York"},
    };
}
}  // namespace

int main() {
    const Way ways[] = {
        {"as history", false, NativeSlotLabelPolicy::Canonical},
        {"live", true, NativeSlotLabelPolicy::Canonical},
        {"live, labels of the feed", true, NativeSlotLabelPolicy::FeedTolerant},
    };
    bool ok = true;
    for (const auto& rows : {closed_days(), gaps(), evenings(), next_day_alone(), named_evenings(), uneven_steps()})
        for (const auto& row : rows)
            for (const auto& way : ways)
                if (!row.feed_labels || way.labels == NativeSlotLabelPolicy::FeedTolerant) ok &= check(row, way);
    return ok ? 0 : 1;
}
