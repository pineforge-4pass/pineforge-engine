#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// On a chart that is run from daily bars each of them is a chart bar, also that of a Saturday which nobody has told.
// Hours with a night apart from the day count this date for Monday, and by them both end with Monday's close. But "no
// script sees a price before its chart has it" (docs/pages/mtf.md), and so the Saturday's bar ends where Monday's
// opens. Each chart bar shows the exchange's own day for its date and the last of the exchange's own hours in it,
// whatever stamps the two files have, for a request that is known before the run and for one made during it. So does
// the first one, a Monday whose night lies on Friday's evening, ahead of its stamp at midnight. Behind the end of the
// exchange's days each bar shows itself, also the Monday right behind the Saturday.
//
// The dates and the prices are made up. The k-th day opens at k. On file it closes at 1000 + k, its last hour at
// 2000 + k and the first one of its night at 3000 + k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first_date = native_calendar::native_civil_days(2025, 1, 6);  // a Monday
constexpr int dates = 4 * 7, saturday = 12;
constexpr Stamp at(int date, int minutes) { return ((first_date + date) * 1440 + minutes) * 60'000; }

struct Hours {
    const char* text;
    int evening, closes;  // in minutes of a date: where a night begins and where the day ends
};
constexpr Hours markets[]{{"1500-0500,0845-1345", 900, 825},
                          {"1500-0500,0845-1345:23456", 900, 825},
                          {"1700-0100,0900-1500", 1020, 900},
                          {"1700-0100,0900-1500:23456", 1020, 900}};
constexpr const char* stamps[]{"their openings", "their closes", "midnight"};

struct Request {
    const char* timeframe;
    bool ahead;    // with lookahead
    double above;  // how far its closes lie above the chart's
};
constexpr Request asked[]{{"D", false, 1000}, {"60", false, 2000}, {"D", true, 1000}};
constexpr std::size_t requests = std::size(asked);

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> reads;  // by chart bar

    Script(const char* hours, bool during) : during_(during) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double shown = 0;
        explicit Made(source::PineRuntimeSecurityCursor given) : cursor(std::move(given)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) shown = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during_ && i < requests; ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || asked[i].ahead) now_[i] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during_ && i < requests; ++i) {
            const auto handle = service.get_or_create({i + 1, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).shown;
        }
        reads.push_back(now_);
    }

    const bool during_;
    std::vector<double> now_ = std::vector<double>(requests);
};

// `of_rows` and `of_file` say where the bars of the run and those of the exchange are stamped, and `ends` whether the
// exchange's days end with the Saturday.
bool check(const Hours& hours, std::size_t of_rows, std::size_t of_file, bool ends, bool during) {
    std::vector<Bar> rows, days, shorter;
    int before = -3;  // the last date that traded: its evening is the night of the next one
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4 && date != saturday) continue;
        const auto k = static_cast<double>(rows.size() + 1);
        const Stamp stamped[]{at(before, hours.evening), at(date, hours.closes), at(date, 0)};
        rows.push_back({k, k, k, k, 1, stamped[of_rows]});
        if (!ends || date <= saturday) days.push_back({k, 1000 + k, k, 1000 + k, 1, stamped[of_file]});
        shorter.push_back({k, 3000 + k, k, 3000 + k, 1, stamped[0]});
        shorter.push_back({k, 2000 + k, k, 2000 + k, 1, at(date, hours.closes - 60)});
        before = date;
    }
    const std::string scene = std::string(hours.text) + ", the run's days at " + stamps[of_rows]
        + ", the exchange's at " + stamps[of_file] + (ends ? " up to the Saturday" : "")
        + (during ? ", made during the run" : "");
    Script script(hours.text, during);
    const bool taken = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()))
        && script.set_native_security_feed("60", shorter.data(), static_cast<int>(shorter.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", "1D");
    if (!taken || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT PLAYED [" << scene << "]: " << script.reads.size() << " chart bars of " << rows.size()
                  << ", '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i)
        for (std::size_t bar = 0; bar < rows.size(); ++bar) {
            const bool filed = bar < days.size() || asked[i].above > 1000;
            const double want = rows[bar].close + (filed ? asked[i].above : 0), got = script.reads[bar][i];
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL [" << scene << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on day " << bar + 1 << ": expected " << want
                      << ", got " << got << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& hours : markets)
        for (std::size_t of_rows = 0; of_rows < std::size(stamps); ++of_rows)
            for (std::size_t of_file = 0; of_file < std::size(stamps); ++of_file)
                for (const bool ends : {false, true})
                    for (const bool during : {false, true}) ok &= check(hours, of_rows, of_file, ends, during);
    return ok ? 0 : 1;
}
