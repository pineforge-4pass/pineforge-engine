#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000, day = 24 * hour;
constexpr Stamp first = 1'893'542'400'000 + 8 * hour;  // 2030-01-02 08:00 UTC

struct Reader final : source::PineStrategyHost {
    struct Row { Stamp at; int completed; double value; bool market, last; };
    std::vector<Row> rows;
    int completed = 0;
    double value = 0;
    Bar latest{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            ++completed;
            value = bar.close;
            latest = bar;
        }
    }
    void on_source_bar(const Bar& bar) override {
        rows.push_back({bar.timestamp, completed, value, session_ismarket_, session_islastbar_});
    }
};

constexpr int second_day = 20300103, later_day = 20300205;

// A list gives `listed` a close at 09:00. 0: no list.
bool check(const char* name, int listed, int slots, std::size_t publish, double price,
           int following_slots = 2, const char* kind = nullptr) {
    const bool dated = listed == second_day;
    Reader reader;
    reader.set_syminfo_type("cfd");
    reader.set_syminfo_timezone("UTC");
    const bool extended = kind && std::string_view(kind) == "extended";
    reader.set_syminfo_session(extended ? "0700-1200:23456" : "0800-1100:23456");
    auto* handle = static_cast<BacktestEngine*>(&reader);
    if (kind) {
        const int rc = strategy_set_syminfo_string(handle, "session_kind", kind);
        if (rc != 0) {
            std::cerr << name << " NOT COMPARED: expected kind result 0, got " << rc << '\n';
            return false;
        }
    }
    if (listed) {
        const int rc = strategy_add_syminfo_session_correction(handle, listed, "0800-0900");
        if (rc != 0) {
            std::cerr << name << " NOT COMPARED: expected correction result 0, got " << rc << '\n';
            return false;
        }
    }
    std::vector<Bar> bars;
    for (int d = 0; d < 3; ++d) {
        const int count = d == 0 ? 6 : d == 1 ? slots : following_slots;
        const Stamp offset = extended ? (d == 0 ? hour : d == 2 ? -hour / 2 : 0) : 0;
        for (int i = 0; i < count; ++i) {
            const double p = 50 + 10 * d + i;
            bars.push_back({p, p, p, p, 1, first + d * day + offset + i * hour / 2});
        }
    }
    reader.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error and " << bars.size()
                  << " rows, got " << reader.last_run_status() << ", '" << reader.last_error()
                  << "' and " << reader.rows.size() << " rows\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (reader.rows[i].at != bars[i].timestamp) {
            std::cerr << name << " NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << reader.rows[i].at << '\n';
            return false;
        }
    }
    bool ok = true;
    for (std::size_t i = 5; i < bars.size(); ++i) {
        const auto& row = reader.rows[i];
        const bool following_close = following_slots == 6 && i + 1 == bars.size();
        const int count = following_close ? 3 : i < publish ? 1 : 2;
        const double expected = following_close ? 75 : i < publish ? 55 : price;
        if (row.completed != count || row.value != expected) {
            std::cerr << name << " FAIL at " << row.at << ": expected count/close "
                      << count << '/' << expected << ", got " << row.completed << '/' << row.value << '\n';
            ok = false;
        }
    }
    if (following_slots == 6 && (reader.latest.open != 70 || reader.latest.volume != 6)) {
        std::cerr << name << " FAIL: expected following day's open/volume 70/6, got "
                  << reader.latest.open << '/' << reader.latest.volume << '\n';
        ok = false;
    }
    if (dated && slots == 4) {
        // Rule: session.ismarket reads the recurring hours, 08:00 to 11:00, never the dated
        // entry; session.islastbar marks the last bar before the dated end, 09:00.
        for (std::size_t i = 6; i < 10; ++i) {
            if (!reader.rows[i].market) {
                std::cerr << name << " FAIL at " << reader.rows[i].at << ": expected ismarket 1, got 0\n";
                ok = false;
            }
        }
        if (!reader.rows[7].last || reader.rows[9].last) {
            std::cerr << name << " FAIL: expected islastbar 1 at 08:30 and 0 at 09:30, got "
                      << reader.rows[7].last << '/' << reader.rows[9].last << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // Rule: a requested day ends where its dated hours end; made-up dates and prices
    bool ok = check("dated", second_day, 2, 7, 61);
    ok &= check("dated with later prints", second_day, 4, 7, 61);
    ok &= check("full day", 0, 6, 11, 65);
    // Recorded: a short day that no list names keeps its usual close, and the next day's first bar shows it.
    ok &= check("undated short day", 0, 2, 8, 61);
    ok &= check("another day listed", later_day, 2, 8, 61);
    // Rule: the declared kind decides whether bars after the close belong to the day
    ok &= check("regular with later prints", 0, 8, 11, 65, 2, "regular");
    // Six bars from 09:00 end at noon with 50+5=55 (count 1); eight from 08:00 end at noon with 60+7=67 (count 2), held at 07:30 next day.
    ok &= check("extended with later prints", 0, 8, 13, 67, 2, "extended");
    ok &= check("next day after later prints", second_day, 4, 7, 61, 6);
    return ok ? 0 : 1;
}
