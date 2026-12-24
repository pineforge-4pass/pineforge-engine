#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The run joins a chart of "2D" or "3D" from daily bars that are stamped when their day ends, a share's at 16:00. There
// "a request of the chart's own length has the days of the chart's bar" (docs/pages/mtf.md), however it is made: in the
// script's text, while the script runs, or inside a request for "D", with lookahead and without it. So none of them
// shows a day behind the chart bar. The dates and the prices are made up: a day trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * 60'000; }

constexpr Stamp first = on(1, 6), last = on(3, 28), saturday = on(2, 15);  // from a Monday to a Friday

struct Days {
    int first = 0, last = 0;  // the numbers of a bar's first and last day, from 1 on
    bool operator!=(const Days& other) const { return first != other.first || last != other.last; }
};
Days days_of(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }
std::string words(const Days& days) {
    return days.last ? "the days " + std::to_string(days.first) + " to " + std::to_string(days.last) : "nothing";
}

// The ways to ask, each without lookahead and with it.
constexpr const char* ways[]{"in the text", "made in the run", "inside a \"D\"", "inside a \"D\" made in the run"};
constexpr std::size_t asks = 8;
constexpr bool ahead(std::size_t ask) { return ask % 2 != 0; }

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Days shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = days_of(bar);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    struct Look {
        Days chart, shown[asks];
    };
    std::vector<Look> looks;

    explicit Script(const char* length) : length_(length) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

    // One request with lookahead and one without it, inside the bar that is evaluated now.
    void ask_inside(std::size_t way) {
        for (std::size_t ask = 2 * way; ask < 2 * way + 2; ++ask) now_.shown[ask] = make(ask);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, length_, input_tf_, false, false);
        register_security_eval(1, length_, input_tf_, true, false);
        register_security_eval(2, "D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 2 && complete) ask_inside(2);
        if (id < 2 && (complete || id == 1)) now_.shown[id] = days_of(bar);
    }
    void on_source_bar(const Bar& bar) override;
    Days make(std::size_t ask) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1 + ask, length_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(length_, ahead(ask), false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).shown;
    }

    const std::string length_;
    Look now_;
};

struct Outer final : RuntimeContextEvaluator {
    Script& script;
    source::PineRuntimeSecurityCursor cursor;

    Outer(Script& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar&, bool complete) {
            const source::PineRuntimeSecurityScope body(script, cursor);
            if (complete) script.ask_inside(3);
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

void Script::on_source_bar(const Bar& bar) {
    ask_inside(1);
    auto& service = runtime_contexts();
    const auto outer = service.get_or_create({100, "D", service.active_context()}, [&] {
        return std::make_unique<Outer>(*this, make_runtime_security_cursor("D", false, false, false));
    });
    service.advance(outer, runtime_security_frontier());
    now_.chart = days_of(bar);
    looks.push_back(now_);
}

// Whether the run took the days of the file, all of them listed or nothing told.
bool play(source::PineStrategyHost& script, const char* chart, bool listed) {
    std::vector<Bar> rows;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = on(1, 1); date <= on(5, 30); ++date) {
        if ((date + 3) % 7 >= 5 && date != saturday) continue;
        list.emplace_back(at(date, 570), at(date, 960));
        if (date < first || date > last) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, at(date, 960)});
    }
    const bool taken = !listed || script.set_symbol_calendar(list);
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    return taken;
}

// "D" on a chart of single days has the chart's length, too, also inside a request for several days. That one counts
// each day "for the next date that trades" (the same page), and its bar holds the days that it holds: with lookahead
// "D" is the first of them, and without it the last.
struct Within final : source::PineStrategyHost {
    struct Look {
        Days outer, first, last;
    };
    std::vector<Look> looks[2];  // the request for several days is known before the run, or made in it

    Within(const char* length, bool looks_ahead) : length_(length), looks_ahead_(looks_ahead) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_type("stock");
        runtime_contexts().enable_history();
    }

private:
    struct Several final : RuntimeContextEvaluator {
        Within& script;
        source::PineRuntimeSecurityCursor cursor;

        Several(Within& host, source::PineRuntimeSecurityCursor made) : script(host), cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                const source::PineRuntimeSecurityScope body(script, cursor);
                script.look_inside(1, bar, complete);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, length_, input_tf_, looks_ahead_, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { look_inside(0, bar, complete); }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto several = service.get_or_create({100, length_, service.active_context()}, [&] {
            return std::make_unique<Several>(
                *this, make_runtime_security_cursor(length_, looks_ahead_, false, false));
        });
        service.advance(several, runtime_security_frontier());
        for (const std::size_t way : {0, 1}) looks[way].push_back(now_[way]);
    }
    void look_inside(std::size_t way, const Bar& outer, bool complete) {
        const auto day = [&](std::uint64_t site, bool ahead) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({site, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("D", ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            return dynamic_cast<Made&>(service.published(handle)).shown;
        };
        const Look now{days_of(outer), day(1, true), day(2, false)};
        if (complete || looks_ahead_) now_[way] = now;
    }

    const std::string length_;
    const bool looks_ahead_;
    Look now_[2];
};

bool check_within(const char* length, bool looks_ahead, bool listed) {
    Within script(length, looks_ahead);
    const bool taken = play(script, "1D", listed);
    const auto name = std::string("\"D\" inside a \"") + length + '"' + (looks_ahead ? " with lookahead" : "")
        + " on a chart of \"1D\"" + (listed ? ", all days listed" : "");
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.looks[0].size() < 50) {
        std::cerr << "NOT COMPARED " << name << ": " << script.looks[0].size() << " bars and '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (const std::size_t way : {0, 1})
        // The first of these bars can begin before the data, and the last one can go on behind them.
        for (std::size_t bar = 10; bar + 5 < script.looks[way].size(); ++bar) {
            const auto& look = script.looks[way][bar];
            const Days begins{look.outer.first, look.outer.first}, ends{look.outer.last, look.outer.last};
            if (look.outer.last && !(look.first != begins) && !(look.last != ends)) continue;
            std::cerr << "FAIL " << name << (way ? ", made in the run" : "") << ", bar " << bar + 1 << " with "
                      << words(look.outer) << ": expected " << words(begins) << " with lookahead and " << words(ends)
                      << " without it, got " << words(look.first) << " and " << words(look.last) << '\n';
            ok = false;
            break;
        }
    return ok;
}

bool check(const char* length, bool listed) {
    Script script(length);
    const bool taken = play(script, length, listed);
    const auto name = std::string("a chart of \"") + length + '"' + (listed ? ", all days listed" : "");
    if (!taken || script.last_run_status() || !script.last_error().empty() || script.looks.size() < 15) {
        std::cerr << "NOT COMPARED " << name << ": " << script.looks.size() << " bars and '" << script.last_error()
                  << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t ask = 0; ask < asks; ++ask) {
        for (std::size_t bar = 1; bar < script.looks.size(); ++bar) {  // the first one can begin before the data
            const auto& look = script.looks[bar];
            if (!(look.shown[ask] != look.chart)) continue;
            std::cerr << "FAIL " << name << ", bar " << bar + 1 << ", " << ways[ask / 2]
                      << (ahead(ask) ? " with lookahead" : "") << ": expected " << words(look.chart) << ", got "
                      << words(look.shown[ask]) << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* length : {"2D", "3D"})
        for (const bool listed : {false, true}) ok &= check(length, listed);
    for (const char* length : {"2D", "3D", "5D"})
        for (const bool looks_ahead : {false, true})
            for (const bool listed : {false, true}) ok &= check_within(length, looks_ahead, listed);
    return ok ? 0 : 1;
}
