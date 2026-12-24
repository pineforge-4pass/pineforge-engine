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

// "A day counts as the date on which it trades, whether your file stamps it at its opening or at its close. Its bar
// holds what trades from the one to the other and nothing of the next day, in every request" (docs/pages/mtf.md). So a
// chart of days shows the same in each request, whichever of the two its file does. Beside hours with a night apart
// from the day some requests took a bar for the day that ends at its stamp, and others for the one behind it. A
// Saturday that trades has the evening of the Friday, on which the usual hours open the Monday. This one opens on the
// Saturday's evening then, whether or not the run is told. "If Monday is off, by the rows or by the run's days off, the
// Saturday's bars are a `D` of their own, and the evening behind them is Tuesday's" (the same page). Its own close says
// which day such a bar is, also where nobody has told the run of it. The dates and the prices are made up: the k-th day
// trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1500-0500,0845-1345:23456";
constexpr Stamp first_date = native_calendar::native_civil_days(2025, 1, 6);  // a Monday
constexpr int dates = 18 * 7, saturday = 33;                                  // 8 February
constexpr Stamp at(int date, int minutes) { return ((first_date + date) * 1440 + minutes) * 60'000; }

enum class Monday { trades, has_no_bar, is_told_off };  // the one behind that Saturday
struct Kind {
    const char* name;
    bool saturday, told, listed;
    Monday monday = Monday::trades;
};
constexpr Kind kinds[]{
    {"from Monday to Friday", false, false, false},
    {"from Monday to Friday, all trading days listed", false, false, true},
    {"a Saturday that nobody has told", true, false, false},
    {"a Saturday with hours of its own", true, true, false},
    {"a Saturday, all trading days listed", true, false, true},
    {"a Saturday that nobody has told and a Monday off", true, false, false, Monday::is_told_off},
    {"a Saturday that nobody has told and a Monday without a bar", true, false, false, Monday::has_no_bar}};

constexpr const char* timeframes[]{"D", "2D", "3D", "W", "2W", "M", "3M"};
constexpr std::size_t requests = 4 * std::size(timeframes);  // written in the script and made during the run
constexpr bool ahead(std::size_t request) { return request % 2 != 0; }
constexpr const char* timeframe(std::size_t request) { return timeframes[request / 2 % std::size(timeframes)]; }
constexpr bool made(std::size_t request) { return request >= requests / 2; }

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<std::string>> reads;  // by chart bar: the first and the last day of each request

    Script() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar shown{};
        explicit Made(source::PineRuntimeSecurityCursor given) : cursor(std::move(given)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) shown = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !made(i); ++i)
            register_security_eval(static_cast<int>(i), timeframe(i), input_tf_, ahead(i), false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto i = static_cast<std::size_t>(id);
        if (complete || ahead(i)) now_[i] = bar;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = requests / 2; i < requests; ++i) {
            const auto handle = service.get_or_create({i, timeframe(i), service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe(i), ahead(i), false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.emplace_back();
        for (const auto& bar : now_)
            reads.back().push_back(std::to_string(static_cast<int>(bar.open)) + '-'
                                   + std::to_string(static_cast<int>(bar.close)));
    }

    std::vector<Bar> now_ = std::vector<Bar>(requests);
};

bool check(const Kind& kind) {
    std::vector<Bar> openings, closes;
    std::vector<std::pair<Stamp, Stamp>> list;
    int before = -3;  // the last date that traded: its evening is the night of the next one
    for (int date = 0; date < dates; ++date) {
        if (date % 7 > 4 && !(kind.saturday && date == saturday)) continue;
        if (kind.monday != Monday::trades && date == saturday + 2) {
            before = date;  // the usual hours open the Tuesday on this evening
            continue;
        }
        const auto k = static_cast<double>(openings.size() + 1);
        openings.push_back({k, k, k, k, 1, at(before, 900)});
        closes.push_back({k, k, k, k, 1, at(date, 825)});
        list.emplace_back(openings.back().timestamp, closes.back().timestamp);
        before = date;
    }
    Script wanted, shown;
    for (auto [script, rows] : {std::pair{&wanted, &openings}, std::pair{&shown, &closes}}) {
        // Without that Monday a bar stamped at the Friday's evening can be the Monday's just as well. So the run with
        // the openings is told of the Saturday then.
        const bool told = kind.told || (kind.monday != Monday::trades && script == &wanted);
        const bool taken = (!kind.listed || script->set_symbol_calendar(list))
            && (!told || script->add_session_correction(20250208, "1500-0500,0845-1345"))
            && (kind.monday != Monday::is_told_off || script->add_session_holiday(20250210));
        if (taken) script->run(rows->data(), static_cast<int>(rows->size()), "1D", "1D");
        if (taken && script->last_error().empty() && script->reads.size() == rows->size()) continue;
        std::cerr << "NOT COMPARED [" << kind.name << "]: expected " << rows->size() << " bars without an error, got "
                  << script->reads.size() << " and '" << script->last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < requests; ++i)
        for (std::size_t bar = 0; bar < closes.size(); ++bar) {
            if (shown.reads[bar][i] == wanted.reads[bar][i]) continue;
            ok = false;
            std::cerr << "FAIL [" << kind.name << "] \"" << timeframe(i) << '"' << (ahead(i) ? " with lookahead" : "")
                      << (made(i) ? ", made while the script runs," : "") << " on day " << bar + 1
                      << ": expected the days " << wanted.reads[bar][i] << " as with stamps at the openings, got "
                      << shown.reads[bar][i] << '\n';
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& kind : kinds) ok &= check(kind);
    return ok ? 0 : 1;
}
