#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A market can trade on a Saturday that its hours leave out. "Only a live run that nobody has told of the
// Saturday gives the week and the month out on Friday" (docs/pages/mtf.md). With lookahead on, the week goes
// on with Saturday's rows. It is still the same week: it keeps its place in the request's history, so
// `close[1]` is the close of the week before, and on Heikin-Ashi bars it keeps its opening. That holds for a
// request written in the script and for one that is made while it runs. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int opens = 570, closes = 960;     // 09:30 and 16:00, in minutes
constexpr int saturday = 12, live_from = 9, last_day = 18;

constexpr Stamp at(int day, int minutes) { return monday + (day * Stamp{1440} + minutes) * minute; }

struct Ask {
    const char* name;
    bool made, heikinashi;
};
constexpr Ask asks[]{{"written", false, false}, {"written, on Heikin-Ashi bars", false, true},
                     {"made during the run", true, false}, {"made during the run, on Heikin-Ashi bars", true, true}};
constexpr std::size_t count = std::size(asks);

// The place in the request's history, the opening and the close.
std::string text(long long place, double open, double close) {
    return "week " + std::to_string(place) + ": " + std::to_string(open) + " to " + std::to_string(close);
}
std::string text(const Bar& bar) { return text(ta::bar_context().bar_index, bar.open, bar.close); }

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = text(bar); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    std::vector<std::vector<std::string>> reads;
    std::string now[count];

    explicit Host(const std::string& hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            if (!asks[i].made)
                register_security_eval(static_cast<int>(i), std::string("W"), input_tf_, true, false, asks[i].heikinashi);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { now[static_cast<std::size_t>(id)] = text(bar); }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < count; ++i) {
            if (!asks[i].made) continue;
            const auto handle = service.get_or_create({100 + i, "W", service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor("W", true, false, false, asks[i].heikinashi));
            });
            service.advance(handle, runtime_security_frontier());
            now[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(std::begin(now), std::end(now));
    }
};

bool check(const std::string& hours, bool with_saturday) {
    // The k-th row trades at k.
    std::vector<Bar> rows;
    std::vector<std::vector<std::string>> want;
    std::size_t known = 0;
    double candle_open = 0, candle_close = 0;  // of the week before
    double first = 0, newest = 0, open = 0;    // of this one
    int week = -1;
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4 && !(with_saturday && day == saturday)) continue;
        for (int time = opens; time < closes; time += 60) {
            const double price = static_cast<double>(rows.size() + 1);
            if (day / 7 != week) {
                // On rows that only rise a week closes its candle in the middle between its opening and its close.
                candle_close = (first + newest) / 2;
                candle_open = week > 0 ? open : candle_close;
                week = day / 7;
                first = price;
                open = (candle_open + candle_close) / 2;
            }
            newest = price;
            rows.push_back({price, price, price, price, 1, at(day, time)});
            if (day < live_from) known = rows.size();
            const auto plain = text(week, first, price), candle = text(week, open, (first + price) / 2);
            want.push_back({plain, candle, plain, candle});
        }
    }
    Host host(hours);
    bool ok = host.stream_begin(rows.data(), static_cast<int>(known), "60", "60");
    for (auto i = known; ok && i < rows.size(); ++i) ok = host.stream_push_bar(rows[i]);
    ok = ok && host.stream_end(false);
    const std::string name = "[" + hours + (with_saturday ? ", a Saturday that trades]" : ", no Saturday]");
    if (!ok || !host.last_error().empty() || host.reads.size() != want.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << want.size() << " chart bars without an error, got "
                  << host.reads.size() << ", '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        std::size_t wrong = 0;
        for (std::size_t bar = known; bar < want.size(); ++bar) {
            if (host.reads[bar][i] == want[bar][i] || wrong++) continue;
            const auto minutes = (rows[bar].timestamp - monday) / minute;
            std::cerr << "FAIL " << name << ' ' << asks[i].name << ", first on day " << minutes / 1440 << " at minute "
                      << minutes % 1440 << ": expected " << want[bar][i] << ", got " << host.reads[bar][i] << '\n';
        }
        if (wrong) std::cerr << "     " << wrong << " of " << want.size() - known << " live chart bars\n";
        ok &= !wrong;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* hours : {"0930-1600:23456", "0930-1600"})
        for (const bool with_saturday : {false, true}) ok &= check(hours, with_saturday);
    return ok ? 0 : 1;
}
