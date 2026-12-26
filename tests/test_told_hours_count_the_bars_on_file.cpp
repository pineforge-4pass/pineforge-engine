#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// The hours of a single date can count its bars from another time than the usual hours of the weekday on which it
// trades, or end later. So do those of a Tuesday behind a Monday off, whose night is Friday's evening: the usual hours
// give that one to the Monday. There a request of 30, 60 or 120 minutes shows the bars of the exchange's own file, each
// from the chart bar on that reaches its close and none ahead of it, whether it stands in the script's text or is made
// while the script runs. An `A` names the time from which the bars count, and a `U` lets the count go on over a break.
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int width = 10;  // of a row, in minutes

// June 2030, in UTC. The 3rd is a Monday.
constexpr Stamp midnight(int day) { return native_calendar::native_civil_days(2030, 6, day) * 1440 * minute; }

// Tuesday to Friday count from 18:00 on the evening before. A Monday has Friday's evening and counts from its opening.
constexpr const char* hours = "1820-0200A1800U0930-1500:3456|1820F3-0200F2U0930-1500:2";

// Trading from one time to another, in minutes from midnight of `day`, and a time from which its bars count. Where the
// count goes on over the break in front of it, the first bar opens by the count, in that break.
struct Piece {
    int day, opens, closes, counted_from;
    bool goes_on = false;
};
Piece evening(int day) { return {day, 1100, 1560, 1080}; }     // 18:20 to 2:00
Piece by_day(int day) { return {day, 570, 900, -360, true}; }  // 9:30 to 15:00

struct Scene {
    const char* name;
    int day_off;  // or 0
    int told;     // the date with hours of its own
    const char* own_hours;
    std::vector<Piece> pieces;
};
const std::vector<Scene> scenes{
    {"a Friday's evening that counts for the Tuesday", 10, 11, "1820F4-0200F3A1800U0930-1500",
     {evening(4), by_day(5), evening(5), by_day(6), evening(6), by_day(7), evening(7), by_day(11), evening(11),
      by_day(12)}},
    {"a Monday without its night", 0, 10, "0930-1500A0900",
     {evening(5), by_day(6), evening(6), by_day(7), {10, 570, 900, 540}, evening(10), by_day(11)}},
    {"a Friday that counts for the Monday", 7, 10, "0930F3-1500F3A0900U1700F3-0300F2U0900-1500",
     {evening(4), by_day(5), evening(5), by_day(6), {7, 570, 900, 540}, {7, 1020, 1620, 540, true},
      {10, 540, 900, 540, true}, evening(10), by_day(11)}},
    {"a Monday that counts for the Tuesday and trades an hour longer", 10, 11, "0930F1-1600F1,0930-1500",
     {evening(5), by_day(6), evening(6), by_day(7), {10, 570, 960, 570}, {11, 570, 900, 570}, evening(11),
      by_day(12)}},
};

// The price at a time names it, so each close shows when it traded.
double price(Stamp at) { return static_cast<double>((at - midnight(1)) / (10 * minute)); }

// The bars of so many minutes in these pieces. The hours cut the first and the last one of a piece.
std::vector<Bar> bars_of(const std::vector<Piece>& pieces, int length, double volume) {
    std::vector<Bar> bars;
    for (const Piece& piece : pieces)
        for (int from = piece.counted_from; from < piece.closes; from += length) {
            if (from + length <= piece.opens) continue;
            const int opens = std::max(from, piece.opens), closes = std::min(from + length, piece.closes);
            const auto first = price(midnight(piece.day) + opens * minute);
            const auto last = price(midnight(piece.day) + closes * minute);
            bars.push_back({first, last, first, last, volume,
                            midnight(piece.day) + (piece.goes_on ? from : opens) * minute});
        }
    return bars;
}

// A request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};
    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool whole) { if (whole) shown = bar; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

class Reader final : public source::PineStrategyHost {
public:
    std::vector<Bar> shown;  // by the request, on each chart bar

    Reader(const Scene& scene, std::string timeframe, bool runs) : timeframe_(std::move(timeframe)), runs_(runs) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        if (scene.day_off && !add_session_holiday(20300600 + scene.day_off)) throw std::runtime_error("the day off");
        if (!add_session_correction(20300600 + scene.told, scene.own_hours)) throw std::runtime_error("the hours");
        configure_pine_strategy(source::PineStrategyConfig{});
        if (runs_) runtime_contexts().enable_history();
    }

private:
    const std::string timeframe_;
    const bool runs_;
    Bar last_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!runs_) register_security_eval(0, timeframe_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool whole) override {
        if (whole) last_ = bar;
    }
    void on_source_bar(const Bar&) override {
        if (runs_) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({0, timeframe_, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe_, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            last_ = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        shown.push_back(last_);
    }
};

std::string clock(Stamp at) {
    const auto since = (at - midnight(1)) / minute;
    const auto two = [](Stamp number) { return (number < 10 ? "0" : "") + std::to_string(number); };
    return "June " + std::to_string(1 + since / 1440) + ", " + two(since % 1440 / 60) + ':' + two(since % 60);
}

std::string words(const Bar& bar) {
    if (!bar.timestamp) return "none";
    const auto at = [](double price) { return clock(midnight(1) + static_cast<Stamp>(price) * 10 * minute); };
    return "the one from " + at(bar.open) + " to " + at(bar.close) + (bar.volume < 1 ? " on file" : " of the rows");
}

bool shows_its_file(const Scene& scene, int length, bool runs) {
    const auto name = std::string(scene.name) + " | " + std::to_string(length) + " minutes | "
        + (runs ? "made while it runs" : "in the script's text");
    const auto rows = bars_of(scene.pieces, width, 1);
    // Its volumes tell a bar on file from one that the run makes of its rows.
    const auto file = bars_of(scene.pieces, length, 0.5);
    Reader reader(scene, std::to_string(length), runs);
    if (!reader.set_native_security_feed(std::to_string(length), file.data(), static_cast<int>(file.size()))) {
        std::cerr << "NOT COMPARED " << name << ": the file isn't taken: " << reader.last_error() << '\n';
        return false;
    }
    reader.run(rows.data(), static_cast<int>(rows.size()), std::to_string(width), std::to_string(width));
    if (!reader.last_error().empty() || reader.shown.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": " << reader.shown.size() << " chart bars of " << rows.size() << ' '
                  << reader.last_error() << '\n';
        return false;
    }
    int wrong = 0;
    for (std::size_t at = 0, over = 0; at < rows.size(); ++at) {
        const auto ends = rows[at].timestamp + width * minute;
        while (over < file.size() && price(ends) >= file[over].close) ++over;
        const Bar want = over ? file[over - 1] : Bar{};
        const Bar& got = reader.shown[at];
        const bool same = got.open == want.open && got.high == want.high && got.low == want.low
            && got.close == want.close && got.volume == want.volume;
        if (same || wrong++) continue;
        std::cerr << "FAIL " << name << ": the chart bar that ends " << clock(ends) << " shows " << words(got)
                  << ", expected " << words(want) << '\n';
    }
    if (wrong > 1) std::cerr << "     and " << wrong - 1 << " chart bars more\n";
    return !wrong;
}
}  // namespace

int main() {
    bool right = true;
    for (const auto& scene : scenes)
        for (const int length : {30, 60, 120})
            for (const bool runs : {false, true}) try {
                right = shows_its_file(scene, length, runs) && right;
            } catch (const std::exception& error) {
                std::cerr << "NOT COMPARED " << scene.name << ": " << error.what() << '\n';
                right = false;
            }
    return right ? EXIT_SUCCESS : EXIT_FAILURE;
}
