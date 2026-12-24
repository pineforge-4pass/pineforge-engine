// Weekend bars on a live stream. Hours that name no days mean Monday to
// Friday, but a feed can hold bars of the weekend too, all of them or a single
// special session. The stream takes them, in its warmup and pushed after it
// alike. It still refuses a slot left out before a bar of the same day, and a
// slot left out of Monday to Friday. Hours that name their days take no bar
// beside them. No bar is missing there, nor before one that comes ahead of the
// day's opening, so the refusal names the bar that lies outside the hours.
//
// Source-free: this TU links the generic kernel alone and runs in the
// kernel-only profile.

#include <pineforge/native_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

int failures = 0;

constexpr std::int64_t kHour = 3'600'000;
constexpr std::int64_t kDay = 24 * kHour;
constexpr std::int64_t kMonday = 1'894'579'200'000;  // 2030-01-14 00:00 UTC

// Days are counted from that Monday, so 4 is Friday, 5 Saturday, 6 Sunday.
enum : int { Mon = 0, Wed = 2, Thu = 3, Fri = 4, Sat = 5, Sun = 6, NextMon = 7, NextTue = 8 };

using Opens = std::vector<std::int64_t>;

// The hourly opens of these trading days. "1700-1600" opens a day at 17:00 of
// the evening before and has 23 of them, "24x7" has 24 from midnight.
Opens hourly(const std::string& session, const std::vector<int>& days) {
    const bool overnight = session != "24x7";
    Opens opens;
    for (int day : days) {
        const std::int64_t first = kMonday + day * kDay - (overnight ? 7 * kHour : 0);
        for (int hour = 0; hour < (overnight ? 23 : 24); ++hour) opens.push_back(first + hour * kHour);
    }
    return opens;
}

// One bar per trading day of "1700-1600", labelled by its open.
Opens daily(const std::vector<int>& days) {
    Opens opens;
    for (int day : days) opens.push_back(kMonday + day * kDay - 7 * kHour);
    return opens;
}

// The first 15-minute opens of these days of "0915-1530". A whole day has 25.
Opens quarters(const std::vector<std::pair<int, int>>& days) {
    Opens opens;
    for (const auto& [day, count] : days)
        for (int slot = 0; slot < count; ++slot)
            opens.push_back(kMonday + day * kDay + 9 * kHour + (slot + 1) * kHour / 4);
    return opens;
}

// A whole day of them, then the slot before the first one of another day.
Opens early(int day, int next) {
    Opens opens = quarters({{day, 25}});
    opens.push_back(kMonday + next * kDay + 9 * kHour);
    return opens;
}

// The 15-minute opens of a day part and of the night that opens on its date,
// from and to in minutes of that date.
Opens day_and_night(int from, int to, int night_from, int night_to, const std::vector<int>& days) {
    Opens opens;
    for (int day : days) {
        for (int at = from; at < to; at += 15) opens.push_back(kMonday + day * kDay + at * kHour / 60);
        for (int at = night_from; at < night_to; at += 15)
            opens.push_back(kMonday + day * kDay + at * kHour / 60);
    }
    return opens;
}

Opens without(Opens opens, std::size_t index) {
    opens.erase(opens.begin() + static_cast<std::ptrdiff_t>(index));
    return opens;
}

struct Host final : NativeStrategyHost {
    int bars = 0;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override { ++bars; }
};

struct Row {
    const char* name;
    const char* session;
    const char* input_tf;
    const char* script_tf;
    Opens opens;
    int refused;  // the first bar the stream refuses, or -1 when it takes them all
    int warm;     // the bars of the warmup when the others are pushed
    // The first missing bar as the refusal names it. A bar can also be outside
    // the hours, with none missing before it. Then the refusal names that one.
    const char* missing = "";
    const char* outside = "";
};

// How a refusal begins. A sentence about the run's hours and lists follows.
bool begins(const std::string& text, const Row& row, const std::string& gap, const std::string& outside) {
    const std::string words = *row.missing ? gap + ": the first missing bar opens at " + row.missing
                                           : outside + ": " + row.outside;
    return text.rfind(words + " (UTC). ", 0) == 0;
}

NativeRunSpec spec_for(const Row& row, NativeSlotLabelPolicy policy) {
    NativeRunSpec spec;
    spec.identity = {"weekend-bars", 1};
    spec.input_tf = row.input_tf;
    spec.script_tf = row.script_tf;
    spec.ticker = "WEEKEND";
    spec.tickerid = "TEST:WEEKEND";
    spec.type = "cfd";
    spec.currency = "USD";
    spec.basecurrency = "USD";
    spec.description = "weekend bars";
    spec.volumetype = "base";
    spec.timezone = "UTC";
    spec.session = row.session;
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.fee_kind = NativeFeeKind::CashPerExecution;
    spec.fee_value = 0.0;
    spec.slot_label_policy = policy;
    return spec;
}

std::vector<Bar> bars_at(const Opens& opens) {
    std::vector<Bar> bars;
    for (std::int64_t open : opens) bars.push_back(Bar{100.0, 101.0, 99.0, 100.0, 1.0, open});
    return bars;
}

void expect(bool held, const Row& row, const char* place, const std::string& got) {
    if (held) return;
    ++failures;
    std::printf("FAIL %s, %s: expected first refused bar %d, got %s\n", row.name, place, row.refused,
                got.c_str());
}

// Every bar is in the warmup.
void check_warmup(const Row& row) {
    const auto bars = bars_at(row.opens);
    Host host;
    host.configure_native(spec_for(row, NativeSlotLabelPolicy::Canonical));
    const bool begun = host.stream_begin(bars.data(), static_cast<int>(bars.size()), "", "");
    const std::string text = begun ? "" : host.last_error();
    // expectation corrected: "follows an in-session gap" alone -> the missing bar behind it, because
    // the refusal of a warmup names the first one too.
    // expectation corrected: the same words, where none is missing -> "lies outside the trading hours"
    // and the bar's own time, because there is no gap (docs/pages/streaming.md).
    const std::string bar = "bar[" + std::to_string(row.refused) + "].timestamp";
    const bool right = begins(text, row, bar + " follows an in-session gap", bar + " lies outside the trading hours");
    expect(row.refused < 0 ? begun : !begun && right, row, "warmup",
           begun ? "all taken" : "'" + text + "'");
}

// The bars after the first `warm` are pushed one by one.
void check_pushed(const Row& row, NativeSlotLabelPolicy policy) {
    const char* place = policy == NativeSlotLabelPolicy::Canonical ? "pushed" : "pushed, feed labels";
    const auto bars = bars_at(row.opens);
    Host host;
    host.configure_native(spec_for(row, policy));
    if (!host.stream_begin(bars.data(), row.warm, "", "")) {
        return expect(false, row, place, "no stream: '" + host.last_error() + "'");
    }
    const int count = static_cast<int>(bars.size());
    int refused = -1;
    for (int i = row.warm; i < count && refused < 0; ++i)
        if (!host.stream_push_bar(bars[static_cast<std::size_t>(i)])) refused = i;
    const std::string text = refused < 0 ? "" : host.last_error();
    // expectation corrected: the gap alone -> the missing bar behind it, because the refusal names the
    // first one.
    // expectation corrected: the gap alone, where none is missing -> a bar outside the trading hours, as
    // for the warmup above.
    const bool right = begins(text, row, "native stream has an in-session gap",
                              "native stream has a bar outside the trading hours");
    expect(refused == row.refused && (refused < 0 || right),
           row, place, "bar " + std::to_string(refused) + " '" + text + "'");
    // A bar taken is a bar the strategy sees.
    if (row.refused < 0 && std::string(row.input_tf) == row.script_tf && host.bars != count)
        expect(false, row, place, std::to_string(host.bars) + " of " + std::to_string(count) + " bars seen");
}

}  // namespace

int main() {
    const std::string open = "1700-1600", named = "1700-1600:23456", always = "24x7";
    // 76 bars a date for "0845-1345,1500-0500", 71 for "1900-0745,0830-1320".
    const auto night_behind = [](const std::vector<int>& days) {
        return day_and_night(525, 825, 900, 1740, days);
    };
    const auto night_ahead = [](const std::vector<int>& days) {
        return day_and_night(510, 800, 1140, 1905, days);
    };
    const std::vector<Row> rows = {
        {"every day fed", "1700-1600", "60", "60",
         hourly(open, {Thu, Fri, Sat, Sun, NextMon, NextTue}), -1, 23},
        {"Friday to Monday", "1700-1600", "60", "60", hourly(open, {Thu, Fri, NextMon}), -1, 23},
        {"a missing Tuesday", "1700-1600", "60", "60", hourly(open, {Mon, Wed}), 23, 23, "2030-01-14 17:00"},
        // Saturday's first slot, then its third.
        {"a slot missing on a Saturday that has begun", "1700-1600", "60", "60",
         without(hourly(open, {Fri, Sat}), 24), 24, 23, "2030-01-18 18:00"},
        {"a Saturday after a missing Friday", "1700-1600", "60", "60", hourly(open, {Thu, Sat}), 23, 23,
         "2030-01-17 17:00"},
        // Friday's last bar, two bars of a Sunday, Monday's first bar.
        {"a special Sunday", "0915-1530", "15", "15",
         quarters({{Fri, 25}, {Sun, 2}, {NextMon, 1}}), -1, 24},
        {"a special Sunday without its first slot", "0915-1530", "15", "15",
         without(quarters({{Fri, 25}, {Sun, 2}}), 25), 25, 24, "2030-01-20 09:15"},
        {"a Saturday beside the named days", "1700-1600:23456", "60", "60",
         hourly(named, {Fri, Sat}), 23, 23, "", "2030-01-18 17:00"},
        // The bar of 9:00, a slot ahead of the opening. Behind a weekend it is none of Sunday's either.
        {"a bar ahead of the opening", "0915-1530", "15", "15", early(Wed, Thu), 25, 25, "", "2030-01-17 09:00"},
        {"a bar ahead of Monday's opening", "0915-1530", "15", "15", early(Fri, NextMon), 25, 25, "",
         "2030-01-21 09:00"},
        {"the same beside named days", "0915-1530:23456", "15", "15", early(Fri, NextMon), 25, 25, "",
         "2030-01-21 09:00"},
        {"24x7, every day fed", "24x7", "60", "60", hourly(always, {Fri, Sat, Sun, NextMon}), -1, 24},
        {"24x7, a slot missing on a Saturday", "24x7", "60", "60",
         without(hourly(always, {Fri, Sat}), 26), 26, 24, "2030-01-19 02:00"},
        {"daily bars, every day fed", "1700-1600", "1D", "1D",
         daily({Thu, Fri, Sat, Sun, NextMon, NextTue}), -1, 1},
        {"daily chart of hourly bars, every day fed", "1700-1600", "60", "1D",
         hourly(open, {Thu, Fri, Sat, Sun, NextMon, NextTue}), -1, 23},
        {"a night behind the day, every day fed", "0845-1345,1500-0500", "15", "15",
         night_behind({Thu, Fri, Sat, Sun, NextMon}), -1, 76},
        {"a night ahead of the day, every day fed", "1900-0745,0830-1320", "15", "15",
         night_ahead({Thu, Fri, Sat, Sun, NextMon}), -1, 71},
        // Saturday's first slot, then its third.
        {"a night behind the day, a slot missing on a Saturday", "0845-1345,1500-0500", "15", "15",
         without(night_behind({Fri, Sat}), 77), 77, 76, "2030-01-19 09:00"},
        {"a night behind the day, a Saturday beside the named days", "0845-1345,1500-0500:23456",
         "15", "15", night_behind({Fri, Sat}), 76, 76, "", "2030-01-19 08:45"},
    };
    for (const Row& row : rows) {
        check_warmup(row);
        check_pushed(row, NativeSlotLabelPolicy::Canonical);
        // A feed's own labels leave the warmup unchecked, and the days it may
        // push are the same.
        if (row.refused < 0) check_pushed(row, NativeSlotLabelPolicy::FeedTolerant);
    }
    std::printf("stream weekend bars: %zu rows, %d failures\n", rows.size(), failures);
    return failures == 0 ? 0 : 1;
}
