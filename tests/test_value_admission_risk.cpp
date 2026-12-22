// Authored before the producers. Only existing host/intent APIs are
// used, so the failure rows compile against the previous header closure and
// fail there because unchecked risk values are stored.
#include <pineforge/run_failure.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_intent_state.hpp"
#include "../src/source/pine_value_admit_risk.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace pineforge {
inline namespace engine_script_run_v23 {
int native_set_selected_window_v1(BacktestEngine*, const pf_selected_window_config_v1*) noexcept;
}
}

using namespace pineforge;
namespace intent = pineforge::source::detail;

namespace {

int checks = 0;
int failures = 0;
int rows_run = 0;
const char* current_row = "setup";
const char* only_row = nullptr;

#define CHECK(condition) do {                                                   \
    ++checks;                                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", current_row, __FILE__,     \
                     __LINE__, #condition);                                    \
    }                                                                          \
} while (0)

constexpr std::int64_t kT0 = 1736121600000LL;
constexpr std::int64_t kMinute = 60000;

enum class Limit { Drawdown, IntradayLoss, PositionSize };
struct LimitCase {
    Limit limit;
    const char* label;
    const char* field;
};
constexpr LimitCase kLimits[] = {
    {Limit::Drawdown, "MAX_DRAWDOWN", "risk.max_drawdown"},
    {Limit::IntradayLoss, "MAX_INTRADAY_LOSS", "risk.max_intraday_loss"},
    {Limit::PositionSize, "MAX_POSITION_SIZE", "risk.max_position_size"},
};

struct ValueCase {
    const char* label;
    double value;
    bool invalid;
};
const ValueCase kValues[] = {
    {"POS_INF", std::numeric_limits<double>::infinity(), true},
    {"NEG_INF", -std::numeric_limits<double>::infinity(), true},
    {"NA", std::numeric_limits<double>::quiet_NaN(), false},
    {"FINITE", 12.5, false},
    {"ZERO", 0.0, false},
    {"NEGATIVE", -12.5, false},
};

Bar bar_at(int index) {
    return {100.0, 100.0, 100.0, 100.0, 1.0, kT0 + index * kMinute};
}

std::vector<Bar> tape() {
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) bars.push_back(bar_at(i));
    return bars;
}

bool same_number(double actual, double expected) {
    return std::isnan(expected) ? std::isnan(actual) : actual == expected;
}

class Fixture final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Fixture&, const Bar&)>;

    explicit Fixture(Script script, double capital = 10000.0) : script_(std::move(script)) {
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.default_qty_value = 1.0;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar& bar) override {
        callbacks.push_back(bar.timestamp);
        script_(*this, bar);
    }

    void prepare_script_run(const Bar*, int, bool) override {
        if (prepare) prepare(*this);
    }

    source::PineReplayRiskConfig risk() const {
        return adapter_.capture_replay_risk_config();
    }

    void restore_risk(const source::PineReplayRiskConfig& saved) {
        adapter_.restore_replay_risk_config(saved);
    }

    std::vector<std::int64_t> callbacks;
    std::function<void(Fixture&)> prepare;

private:
    Script script_;
};

void set_limit(Fixture& host, Limit limit, double value, bool percent) {
    switch (limit) {
    case Limit::Drawdown: host.set_pine_risk_max_drawdown(value, percent); break;
    case Limit::IntradayLoss: host.set_pine_risk_max_intraday_loss(value, percent); break;
    case Limit::PositionSize: host.set_pine_risk_max_position_size(value); break;
    }
}

double read_limit(const source::PineReplayRiskConfig& snapshot, Limit limit) {
    switch (limit) {
    case Limit::Drawdown: return snapshot.max_drawdown;
    case Limit::IntradayLoss: return snapshot.max_intraday_loss;
    case Limit::PositionSize: return snapshot.max_position_size;
    }
    throw std::logic_error("unknown test limit");
}

void check_same_risk(const source::PineReplayRiskConfig& actual,
                     const source::PineReplayRiskConfig& expected) {
    CHECK(actual.direction == expected.direction);
    CHECK(actual.max_cons_loss_days == expected.max_cons_loss_days);
    CHECK(same_number(actual.max_drawdown, expected.max_drawdown));
    CHECK(actual.max_drawdown_percent == expected.max_drawdown_percent);
    CHECK(same_number(actual.max_intraday_loss, expected.max_intraday_loss));
    CHECK(actual.max_intraday_loss_percent == expected.max_intraday_loss_percent);
    CHECK(same_number(actual.max_position_size, expected.max_position_size));
    CHECK(actual.cap_attachment == expected.cap_attachment);
    CHECK(actual.cap_configuration.limit == expected.cap_configuration.limit);
    CHECK(actual.cap_configuration.skip_noop_market == expected.cap_configuration.skip_noop_market);
    CHECK(actual.cap_configuration.defer_pooc_close == expected.cap_configuration.defer_pooc_close);
    CHECK(actual.cap_configuration.count_pooc_full_close == expected.cap_configuration.count_pooc_full_close);
    CHECK(actual.cap_declared == expected.cap_declared);
}

void set_six_valid(Fixture& host) {
    host.set_pine_risk_direction(1);
    host.set_pine_risk_max_cons_loss_days(3);
    host.set_pine_risk_max_drawdown(20.0, true);
    host.set_pine_risk_max_intraday_loss(10.0, true);
    host.set_pine_risk_max_intraday_filled_orders(4);
    host.set_pine_risk_max_position_size(7.0);
}

void check_six_valid(const source::PineReplayRiskConfig& risk) {
    CHECK(risk.direction == 1);
    CHECK(risk.max_cons_loss_days == 3);
    CHECK(risk.max_drawdown == 20.0);
    CHECK(risk.max_drawdown_percent);
    CHECK(risk.max_intraday_loss == 10.0);
    CHECK(risk.max_intraday_loss_percent);
    CHECK(risk.cap_configuration.limit == 4);
    CHECK(risk.cap_attachment == compat::pine::CapAttachment::LegacySource);
    CHECK(risk.cap_declared == 0);
    CHECK(risk.cap_configuration.skip_noop_market);
    CHECK(risk.cap_configuration.defer_pooc_close);
    CHECK(risk.cap_configuration.count_pooc_full_close);
    CHECK(risk.max_position_size == 7.0);
}

void select_from(Fixture& host, int start_bar) {
    pf_selected_window_config_v1 window{};
    window.struct_size = static_cast<std::uint32_t>(sizeof window);
    window.version = 1;
    window.start_ms = bar_at(start_bar).timestamp;
    window.end_ms = bar_at(10).timestamp;
    CHECK(native_set_selected_window_v1(&host, &window) == 0);
}

void check_failed(const Fixture& host, const char* field) {
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(!host.last_error().empty());
    CHECK(std::strcmp(run_failure_code_of(host), "strategy_value_invalid") == 0);
    const std::string args = std::string("{\"field\":\"") + field
        + "\",\"reason\":\"nonfinite\"}";
    CHECK(std::strcmp(run_failure_args_of(host), args.c_str()) == 0);
    CHECK(host.trade_count() == 0);
}

void check_completed(const Fixture& host, int trades = 0) {
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.last_error().empty());
    CHECK(std::strcmp(run_failure_code_of(host), "") == 0);
    CHECK(host.trade_count() == trades);
}

void host_row(const LimitCase& limit, const ValueCase& value,
              int start_bar, bool percent) {
    // expectation corrected: rejected -> accepted for positive infinity
    // in daily loss and drawdown, cash and percent. Recorded on TradingView: with
    // each of the four, the script trades on past a loss that a small limit stops.
    // These six-bar runs were re-pinned without a reading for this fixture.
    const bool unbounded = value.value == std::numeric_limits<double>::infinity()
        && limit.limit != Limit::PositionSize;
    // expectation corrected: missing position size accepted -> rejected, because
    // a declared cap must be positive even before trading starts.
    // expectation corrected: drawdown of zero or below accepted -> rejected. Recorded
    // on TradingView: zero stops the script with "It must be > 0". That a negative
    // number the script works out stops it too is derived.
    const bool invalid_argument = !value.invalid
        && (limit.limit == Limit::PositionSize ? !(value.value > 0) : value.value <= 0);
    const bool invalid = (value.invalid && !unbounded) || invalid_argument;
    bool reached = false;
    Fixture host([&](Fixture& self, const Bar& bar) {
        if (bar.timestamp != kT0) return;
        reached = true;
        const auto before = self.risk();
        const auto* state = intent::selected_intents(self);
        const std::size_t rows_before = state ? state->rows.size() : 0;
        try {
            set_limit(self, limit.limit, value.value, percent);
        } catch (...) {
            // An invalid setter must reject before capture and before any live
            // write, including before setting a sticky percent flag.
            check_same_risk(self.risk(), before);
            if (state) CHECK(state->rows.size() == rows_before);
            throw;
        }
        CHECK(!invalid);
        CHECK(same_number(read_limit(self.risk(), limit.limit), value.value));
    });
    if (start_bar >= 0) select_from(host, start_bar);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    CHECK(reached);
    if (invalid_argument) {
        CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
        CHECK(std::strcmp(run_failure_code_of(host), "pine_invalid_argument") == 0);
        // The stop names the function the script called.
        const std::string function = std::string("strategy.") + limit.field;
        CHECK(std::string(run_failure_args_of(host)).find(
            "\"function\":\"" + function + "\",\"rule\":\"must_be_positive\"") != std::string::npos);
        CHECK(host.last_error().find(
            " argument in '" + function + "'. It must be > 0.") != std::string::npos);
        CHECK(host.trade_count() == 0);
        CHECK(host.callbacks.size() == 1);
    } else if (invalid) {
        check_failed(host, limit.field);
        CHECK(host.callbacks.size() == 1);
    } else {
        check_completed(host);
        CHECK(host.callbacks.size() == bars.size());
        CHECK(same_number(read_limit(host.risk(), limit.limit), value.value));
    }
}

void six_setters_control(bool selected) {
    Fixture host([](Fixture& self, const Bar& bar) {
        if (bar.timestamp == kT0) {
            set_six_valid(self);
            check_six_valid(self.risk());
            self.set_pine_risk_max_drawdown(25.0, false);
            self.set_pine_risk_max_intraday_loss(15.0, false);
            // Both drawdown orders keep the percent amount beside the cash amount.
            CHECK(self.risk().max_drawdown == 25.0 && self.risk().max_drawdown_percent == 20.0);
            // The daily loss that switches units across days keeps both amounts.
            CHECK(self.risk().max_intraday_loss == 15.0 && self.risk().max_intraday_loss_percent == 10.0);
        }
    });
    if (selected) select_from(host, 2);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
    const auto risk = host.risk();
    CHECK(risk.direction == 1);
    CHECK(risk.max_cons_loss_days == 3);
    CHECK(risk.cap_configuration.limit == 4);
    CHECK(risk.max_position_size == 7.0);
    // Both drawdown orders keep the same pair through replay.
    CHECK(risk.max_drawdown == 25.0 && risk.max_drawdown_percent == 20.0);
    // The daily loss that switches units across days needs both amounts after replay.
    CHECK(risk.max_intraday_loss == 15.0 && risk.max_intraday_loss_percent == 10.0);
}

void repeated_loss_snapshot() {
    Fixture host([](Fixture& self, const Bar&) {
        // Only the first run declares these limits (the fixture keeps its callback log).
        if (self.callbacks.size() != 1) return;
        self.set_pine_risk_max_drawdown(10, false);
        self.set_pine_risk_max_drawdown(20, false);
        self.set_pine_risk_max_intraday_loss(2, true);
        self.set_pine_risk_max_intraday_loss(4, true);
        const auto saved = self.risk();
        CHECK(saved.drawdown.amounts[0] == 10);
        CHECK(saved.intraday_loss.amounts[1] == 2);
        self.set_pine_risk_max_drawdown(1, false);
        self.set_pine_risk_max_intraday_loss(1, true);
        self.restore_risk(saved);
        check_same_risk(self.risk(), saved);
        try {
            self.set_pine_risk_max_intraday_loss(0, true);
            CHECK(false);
        } catch (const std::invalid_argument&) {
            check_same_risk(self.risk(), saved);
        }
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.risk().max_drawdown == 10);
    CHECK(host.risk().max_intraday_loss == 2);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.callbacks.size() == 2 * bars.size());
    CHECK(!host.risk().drawdown.amounts[0]);
    CHECK(!host.risk().intraday_loss.amounts[1]);
}

void check_entries(int side, std::initializer_list<int> directions,
                   int after_entry, int after_opposite) {
    const auto declare = [&](Fixture& host) {
        for (int direction : directions) host.set_pine_risk_direction(direction);
    };
    const auto bars = tape();
    for (bool before_run : {true, false}) {
        Fixture host([&](Fixture& self, const Bar&) {
            switch (self.pine_bar_index()) {
            case 0:
                if (!before_run) declare(self);
                self.strategy_entry("first", side > 0);
                break;
            case 1:
                CHECK(self.live_position_size() == after_entry);
                self.strategy_entry("opposite", side < 0);
                break;
            case 2:
                CHECK(self.live_position_size() == after_opposite);
                if (after_opposite == 0) self.strategy_entry("from flat", side < 0);
                break;
            }
        });
        if (before_run) declare(host);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(host.last_error().empty());
        CHECK(host.callbacks.size() == bars.size());
        CHECK(host.live_position_size() == after_opposite);
        CHECK(host.trade_count() == (after_entry == 0 ? 0 : 1));
        if (host.trade_count() == 1) {
            const Trade trade = host.get_trade(0);
            CHECK(trade.is_long == (side > 0));
            CHECK(trade.entry_id == "first" && trade.exit_id == "opposite");
            CHECK(trade.entry_bar_index == 1 && trade.exit_bar_index == 2);
            CHECK(trade.qty == 1 && trade.entry_price == 100 && trade.exit_price == 100);
        }
    }
}

void allow_entry_in_one_side(int side) {
    // The short side with all (all then short, short then all) mirrors the long side
    // with all; not measured.
    check_entries(side, {0}, side, -side);
    check_entries(side, {side}, side, 0);
    check_entries(side, {0, side}, side, 0);
    check_entries(side, {side, 0}, side, 0);
}

void allow_entry_in_neither_side() {
    // Measured 2026-12-16: after long only and then short only (either order), no
    // entry opens from flat, and an entry against a held position only closes it.
    check_entries(1, {1, -1}, 0, 0);
    check_entries(-1, {-1, 1}, 0, 0);
}

void integer_domain_control() {
    Fixture host([](Fixture& self, const Bar&) {
        for (int value : {std::numeric_limits<int>::min(), -1, 0, 1,
                          std::numeric_limits<int>::max()}) {
            self.set_pine_risk_direction(value);
            const auto risk = self.risk();
            // Measured 2026-12-16: every allow_entry_in call narrows the allowed sides
            // and a later call gives none back. Across bars: derived (the kept set; the
            // measured scripts repeat the same calls every bar, so a per-bar restart is
            // not ruled out).
            const bool before_first_positive = self.pine_bar_index() == 0 && value <= 0;
            CHECK(risk.direction == (before_first_positive ? -1 : 2));
        }
        for (int value : {1, std::numeric_limits<int>::max()}) {
            self.set_pine_risk_max_cons_loss_days(value);
            CHECK(self.risk().max_cons_loss_days == 1);
        }
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
}

void missing_losing_days() {
    const auto bars = tape();
    for (bool before_run : {false, true}) {
        Fixture host([&](Fixture& self, const Bar& bar) {
            if (bar.timestamp != kT0) return;
            if (!before_run) self.set_pine_risk_max_cons_loss_days(na<double>());
            self.strategy_entry("first", true);
        });
        if (before_run) host.set_pine_risk_max_cons_loss_days(na<int>());
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
        check_completed(host);
        CHECK(host.callbacks.size() == bars.size());
        CHECK(host.live_position_size() == 0);
        CHECK(host.report_trade_count() == 0);
    }
    // Neither order restores permission: even 0 completed losses is
    // not less than an undefined limit.
    for (bool missing_first : {false, true}) {
        Fixture host([&](Fixture& self, const Bar&) {
            if (self.pine_bar_index() != 0) return;
            self.set_pine_risk_max_cons_loss_days(missing_first ? na<int>() : 3);
            self.set_pine_risk_max_cons_loss_days(missing_first ? 3 : na<int>());
            self.strategy_entry("blocked", true);
        });
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        check_completed(host);
        CHECK(host.callbacks.size() == bars.size());
        CHECK(is_na(host.risk().max_cons_loss_days));
        CHECK(host.live_position_size() == 0);
    }
}

void repeated_counts(bool days, int first, int second, bool repeat, bool later) {
    for (bool buy : {true, false}) {
        const auto set = [days](Fixture& host, int count) {
            if (days) host.set_pine_risk_max_cons_loss_days(count);
            else host.set_pine_risk_max_intraday_filled_orders(count);
        };
        const auto limit = [days](const Fixture& host) {
            const auto risk = host.risk();
            return days ? risk.max_cons_loss_days : risk.cap_configuration.limit;
        };
        // One fill at 100 on bar 3 spends 1 of 1. For the day limit,
        // +1 * (99 - 100) = -1 or -1 * (101 - 100) = -1 by day end.
        // One loss in one day forces the exit at the next open, bar 5.
        auto bars = tape();
        const double end = buy ? 99 : 101;
        bars[4] = {end, end, end, end, 1, kT0 + 4 * kMinute};
        bars[5] = {end, end, end, end, 1, kT0 + 1440 * kMinute};
        Fixture host([&](Fixture& self, const Bar&) {
            const int i = self.pine_bar_index();
            if (i == 0) CHECK(limit(self) == 4);
            if (self.callbacks.size() <= bars.size()) {
                if (later) {
                    set(self, i < 2 ? first : second);
                } else if (i == 0 || repeat) {
                    set(self, first);
                    set(self, second);
                }
                CHECK(limit(self) == (later && i < 2 ? 3 : 1));
            }
            if (i == 2) self.strategy_entry("one", buy);
        });
        host.set_syminfo_session("24x7");
        host.set_syminfo_timezone("UTC");
        // Host writes replace: 1 then 4 leaves 4. Only the first run
        // tightens to 1; one fill or one losing day is less than 4.
        set(host, 1);
        set(host, 4);
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(host.last_error().empty() && host.callbacks.size() == bars.size());
        CHECK(host.live_position_size() == 0);
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            const auto trade = host.get_trade(0);
            CHECK(trade.is_long == buy && trade.qty == 1);
            CHECK(trade.entry_bar_index == 3 && trade.exit_bar_index == (days ? 5 : 3));
            CHECK(trade.pnl == (days ? -1 : 0));
        }
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        check_completed(host);
        CHECK(host.callbacks.size() == 2 * bars.size());
        CHECK(host.live_position_size() == (buy ? 1 : -1));
    }
}

void host_and_script_limits() {
    const auto set = [](Fixture& host, int n) {
        host.set_pine_risk_max_cons_loss_days(n);
        host.set_pine_risk_max_intraday_filled_orders(n);
        host.set_pine_risk_max_position_size(n);
        host.set_pine_risk_max_intraday_loss(n, false);
        host.set_pine_risk_max_drawdown(n, false);
    };
    const auto check = [](const Fixture& host, int n) {
        const auto risk = host.risk();
        CHECK(risk.max_cons_loss_days == n && risk.cap_configuration.limit == n);
        CHECK(risk.max_position_size == n);
        CHECK(risk.max_intraday_loss == n && risk.max_drawdown == n);
    };
    const auto bars = tape();
    for (int initial : {1, 4}) {
        Fixture host([&](Fixture& self, const Bar&) {
            if (self.pine_bar_index() != 0) return;
            check(self, initial);
            if (self.callbacks.size() == 1) {
                // min(host 1, script 4) = min(host 4, script 1) = 1.
                set(self, 5 - initial);
                check(self, 1);
            }
        });
        set(host, 5 - initial);
        set(host, initial);
        for (int run : {1, 2}) {
            host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
            check_completed(host);
            CHECK(host.callbacks.size() == run * bars.size());
            check(host, run == 1 ? 1 : initial);
        }
    }
}

void invalid_losing_days() {
    const auto bars = tape();
    const auto reject = [&](auto count) {
        Fixture host([&](Fixture& self, const Bar&) {
            self.set_pine_risk_max_cons_loss_days(count);
            self.strategy_entry("after invalid count", true);
        });
        const auto before = host.risk();
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
        CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
        CHECK(host.last_run_status() != 0 && !host.last_error().empty());
        CHECK(std::strcmp(run_failure_code_of(host), "pine_invalid_argument") == 0);
        CHECK(host.last_error().find("It must be at least 1.") != std::string::npos);
        // expectation corrected: count -> RE10001, because the argument carries the Pine error code.
        CHECK(std::strcmp(run_failure_args_of(host),
            R"({"argument":"RE10001","function":"strategy.risk.max_cons_loss_days","rule":"must_be_positive"})") == 0);
        CHECK(host.callbacks.size() == 1);
        check_same_risk(host.risk(), before);
        ReportC report{};
        host.fill_report(&report);
        CHECK(report.total_trades == 0 && report.trades == nullptr);
        CHECK(report.equity_curve_len == 0 && report.equity_curve == nullptr);
        BacktestEngine::free_report(&report);
    };
    reject(0);
    reject(-1);
    reject(0.5);
}

// expectation corrected: zero and negative fill counts accepted -> rejected,
// because a script must give a positive count when it sets a daily limit.
void invalid_fill_count(int count, int bar_index = 0) {
    Fixture host([&](Fixture& self, const Bar&) {
        if (self.pine_bar_index() != bar_index) return;
        const auto before = self.risk();
        const auto* state = intent::selected_intents(self);
        const auto rows = state ? state->rows.size() : 0;
        try {
            self.set_pine_risk_max_intraday_filled_orders(count);
        } catch (const std::invalid_argument&) {
            check_same_risk(self.risk(), before);
            if (state) CHECK(state->rows.size() == rows);
            throw;
        }
        self.strategy_entry("after invalid count", true);
    });
    if (bar_index) host.set_pine_risk_max_intraday_filled_orders(3);
    else select_from(host, 2);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(host.last_run_status() != 0);
    CHECK(std::strcmp(run_failure_code_of(host), "pine_invalid_argument") == 0);
    CHECK(std::strcmp(run_failure_args_of(host),
        R"({"argument":"RE10001","function":"strategy.risk.max_intraday_filled_orders","rule":"must_be_positive"})") == 0);
    CHECK(host.last_error().find("Error on bar " + std::to_string(bar_index) +
        ": Invalid value of the 'count' argument (" + std::to_string(count) +
        ") in the 'strategy.risk.max_intraday_filled_orders' function. It must be > 0.") != std::string::npos);
    CHECK(host.callbacks.size() == static_cast<std::size_t>(bar_index + 1));
    CHECK(host.trade_count() == 0);
    ReportC report{};
    host.fill_report(&report);
    CHECK(report.total_trades == 0 && report.trades == nullptr);
    // expectation corrected: 0 -> bar_index, because a failed run keeps
    // the equity points of completed bars, excluding the failing bar.
    CHECK(report.equity_curve_len == bar_index);
    CHECK((report.equity_curve != nullptr) == (bar_index != 0));
    if (report.equity_curve && report.equity_curve_len == bar_index) {
        for (int i = 0; i < bar_index; ++i) {
            CHECK(report.equity_curve[i].time_ms == bars[i].timestamp);
            CHECK(report.equity_curve[i].equity == 10000.0);
        }
    }
    BacktestEngine::free_report(&report);
}

void accepted_fill_count(int count, int expected) {
    Fixture host([&](Fixture& self, const Bar&) {
        if (self.pine_bar_index() == 0) self.set_pine_risk_max_intraday_filled_orders(count);
        else if (count == 1) {
            self.set_pine_risk_max_intraday_filled_orders(na<int>());
            self.set_pine_risk_max_intraday_filled_orders(std::numeric_limits<int>::max());
        }
        CHECK(self.risk().cap_configuration.limit == expected);
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
}

void daily_fill_orders(std::initializer_list<int> limits) {
    // The first order of each day buys two. The next call sells two
    // only if the daily limit did not already end trading at the buy.
    const auto tomorrow = kT0 + 1440 * kMinute;
    const std::vector<Bar> bars{
        {100, 100, 100, 100, 1, kT0},
        {101, 101, 101, 101, 1, kT0 + kMinute},
        {102, 102, 102, 102, 1, kT0 + 2 * kMinute},
        {103, 103, 103, 103, 1, kT0 + 3 * kMinute},
        {104, 104, 104, 104, 1, tomorrow},
        {105, 105, 105, 105, 1, tomorrow + kMinute},
        {106, 106, 106, 106, 1, tomorrow + 2 * kMinute},
    };
    Fixture host([&](Fixture& self, const Bar&) {
        const int i = self.pine_bar_index();
        if (i < static_cast<int>(limits.size()))
            self.set_pine_risk_max_intraday_filled_orders(limits.begin()[i]);
        if (i == 1 || i == 4) self.strategy_order("buy", true, 2);
        if (i == 2 || i == 5) self.strategy_order("sell", false, 2);
    });
    host.set_syminfo_session("24x7");
    host.set_syminfo_timezone("UTC");
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.last_error().empty());
    if (host.callbacks.size() != bars.size() || host.trade_count() != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: expected 7 bars and 2 trades, got %zu and %d\n",
                     current_row, host.callbacks.size(), host.trade_count());
        ++failures;
        return;
    }
    CHECK(host.live_position_size() == 0);
    const auto first = host.get_trade(0);
    const auto second = host.get_trade(1);
    CHECK(first.is_long && first.entry_bar_index == 2 && first.entry_price == 102 && first.qty == 2);
    CHECK(second.is_long && second.entry_bar_index == 5 && second.entry_price == 105 && second.qty == 2);
    if (limits.size()) {
        const char* reason = "Close Position (Max number of filled orders in one day)";
        CHECK(first.exit_bar_index == 2 && first.exit_price == 102 && first.exit_comment == reason);
        CHECK(second.exit_bar_index == 5 && second.exit_price == 105 && second.exit_comment == reason);
    } else {
        CHECK(first.exit_bar_index == 3 && first.exit_price == 103 && first.exit_id == "sell");
        CHECK(second.exit_bar_index == 6 && second.exit_price == 106 && second.exit_id == "sell");
    }
}

template<class Declare>
void invalid_position_size(Declare declare, bool second = false) {
    source::PineReplayRiskConfig before;
    Fixture host([&](Fixture& self, const Bar& bar) {
        if (bar.timestamp != kT0) return;
        if (second) self.set_pine_risk_max_position_size(2);
        before = self.risk();
        const auto* state = intent::selected_intents(self);
        const auto rows = state ? state->rows.size() : 0;
        try {
            declare(self);
        } catch (const std::invalid_argument&) {
            check_same_risk(self.risk(), before);
            if (state) CHECK(state->rows.size() == rows);
            throw;
        }
        self.strategy_entry("after invalid cap", true);
    });
    if (second) select_from(host, 2);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(host.last_run_status() != 0);
    CHECK(std::strcmp(run_failure_code_of(host), "pine_invalid_argument") == 0);
    CHECK(std::strcmp(run_failure_args_of(host),
        R"({"argument":"RE10001","function":"strategy.risk.max_position_size","rule":"must_be_positive"})") == 0);
    CHECK(host.last_error().find(
        "Invalid value of the 'contracts' argument in 'strategy.risk.max_position_size'. "
        "It must be > 0.") != std::string::npos);
    CHECK(host.callbacks.size() == 1 && host.callbacks.front() == kT0);
    check_same_risk(host.risk(), before);
    ReportC report{};
    host.fill_report(&report);
    CHECK(report.total_trades == 0 && report.trades == nullptr);
    CHECK(report.equity_curve_len == 0 && report.equity_curve == nullptr);
    BacktestEngine::free_report(&report);
}

void nonpositive_position_size(double contracts, bool second = false) {
    invalid_position_size([contracts](Fixture& self) {
        self.set_pine_risk_max_position_size(contracts);
    }, second);
}

void missing_position_cap_snapshot() {
    invalid_position_size([](Fixture& self) {
        auto saved = self.risk();
        saved.max_position_size = na<double>();
        source::assert_admitted_pine_replay_risk_config(saved);
    });
}

void no_position_cap_snapshot() {
    Fixture host([](Fixture& self, const Bar&) {
        if (self.pine_bar_index() != 0) return;
        const auto saved = self.risk();
        CHECK(saved.max_position_size == 0.0);
        source::assert_admitted_pine_replay_risk_config(saved);
        self.restore_risk(saved);
        check_same_risk(self.risk(), saved);
        self.strategy_entry("uncapped", true);
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
    CHECK(host.live_position_size() == 1);
}

// A snapshot without a drawdown is fine. One that declares zero is not, in either unit.
void drawdown_snapshot() {
    source::assert_admitted_pine_replay_risk_config({});
    for (bool percent : {false, true}) {
        source::PineReplayRiskConfig snapshot;
        snapshot.drawdown.amounts[percent] = 0.0;
        bool refused = false;
        try {
            source::assert_admitted_pine_replay_risk_config(snapshot);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        CHECK(refused);
    }
}

constexpr double market_price = std::numeric_limits<double>::quiet_NaN();

void no_position_cap_call() {
    Fixture host([](Fixture& self, const Bar&) {
        if (self.pine_bar_index() == 0)
            self.strategy_entry("uncapped", true, market_price, market_price, 5);
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
    CHECK(host.live_position_size() == 5);
}

void repeated_position_cap(int first, int second, bool every_bar) {
    Fixture host([&](Fixture& self, const Bar&) {
        const int i = self.pine_bar_index();
        if (i == 0 || every_bar) {
            self.set_pine_risk_max_position_size(first);
            self.set_pine_risk_max_position_size(second);
        }
        // Either order leaves min(1, 3) = 1. Buy one of five, then
        // sell 1 + 1 to turn the long into a short of one.
        if (i == 0) self.strategy_entry("long", true, market_price, market_price, 5);
        if (i == 1) CHECK(self.live_position_size() == 1);
        if (i == 2) self.strategy_entry("turn", false, market_price, market_price, 5);
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    CHECK(host.last_error().empty() && host.callbacks.size() == bars.size());
    CHECK(host.risk().max_position_size == 1);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) CHECK(host.get_trade(0).qty == 1);
    CHECK(host.live_position_size() == -1);
}

void lower_position_cap() {
    Fixture host([](Fixture& self, const Bar&) {
        const int i = self.pine_bar_index();
        self.set_pine_risk_max_position_size(i < 2 ? 3 : 1);
        // Buy min(5, 3) = 3. With three still held, min(5, 1 - 3) = -2 opens
        // a long lot of -2 and closes no trade. Lowering the cap alone sells nothing.
        if (i == 0 || i == 2) self.strategy_entry("buy", true, market_price, market_price, 5);
        // expectation corrected: 3 -> 1, because above the limit an entry's units are below
        // zero. Recorded on TradingView for a position held above the limit; that a second
        // call lowered the limit is derived.
        if (i > 0) CHECK(self.live_position_size() == (i < 3 ? 3 : 1));
    });
    source::PineStrategyConfig config;
    config.pyramiding = 2;
    host.configure_pine_strategy(config);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
    CHECK(host.risk().max_position_size == 1);
    CHECK(host.live_position_size() == 1);
}

void position_cap_across_runs() {
    const auto bars = tape();
    Fixture host([&](Fixture& self, const Bar&) {
        const int i = self.pine_bar_index();
        if (i == 0) CHECK(self.risk().max_position_size == 4);
        if (self.callbacks.size() <= bars.size()) {
            self.set_pine_risk_max_position_size(3);
            if (i == 1) self.set_pine_risk_max_position_size(1);
        }
        // The one bar with 1 still leaves min(3, 1, 3) = 1 on bar 3.
        // Without script calls the host's last setting leaves 4 of 5.
        if (i == 3) self.strategy_entry("short", false, market_price, market_price, 5);
    });
    host.set_pine_risk_max_position_size(2);
    host.set_pine_risk_max_position_size(4);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
    CHECK(host.risk().max_position_size == 1);
    CHECK(host.live_position_size() == -1);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.callbacks.size() == 2 * bars.size());
    CHECK(host.live_position_size() == -4);
}

void restore_position_cap() {
    Fixture host([](Fixture& self, const Bar&) {
        if (self.pine_bar_index() != 0) return;
        self.set_pine_risk_max_position_size(2);
        const auto saved = self.risk();
        self.set_pine_risk_max_position_size(1);
        self.restore_risk(saved);
        // Restore replaces the book's limit, so min(5, 2) = 2, not 1.
        self.strategy_entry("buy", true, market_price, market_price, 5);
    });
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    check_completed(host);
    CHECK(host.callbacks.size() == bars.size());
    CHECK(host.risk().max_position_size == 2);
    CHECK(host.live_position_size() == 2);
}

// Derived prices: two units lose 20,000,
// then 60,000. Selling one makes the drawdown test look at both units.
// With no stop the script closes the other and trades again on day four.
template<class SetLimit>
void trading_past_limit(SetLimit set, double amount, const char* first_exit, const char* last_exit,
                        int trades) {
    constexpr double market = std::numeric_limits<double>::quiet_NaN();
    Fixture host([&](Fixture& s, const Bar&) {
        switch (s.pine_bar_index()) {
        case 0:
            set(s, amount);
            s.strategy_entry("pair", true, market, market, 2);
            break;
        case 2: s.strategy_close("pair", "cut", 1); break;
        case 3: s.strategy_close_all("balance"); break;
        case 5: s.strategy_entry("later", true); break;
        case 6: s.strategy_close_all("done"); break;
        }
    }, 1'000'000);
    host.set_syminfo_session("24x7");
    host.set_syminfo_timezone("UTC");
    const auto flat = [](int minute, double price) {
        return Bar{price, price, price, price, 1, kT0 + minute * kMinute};
    };
    const Bar bars[] = {
        flat(0, 40'000), flat(1, 40'000), flat(2, 30'000), flat(3, 10'000),
        flat(4, 10'000), flat(3 * 1440, 10'000), flat(3 * 1440 + 1, 10'000),
        flat(3 * 1440 + 2, 10'000),
    };
    host.run(bars, 8, "1", "1");
    if (host.last_run_status() || !host.last_error().empty() || host.callbacks.size() != 8) {
        std::fprintf(stderr, "NOT COMPARED %s: expected status 0, no error, 8 bars; got %d, '%s', %zu\n",
                     current_row, host.last_run_status(), host.last_error().c_str(), host.callbacks.size());
        ++failures;
        return;
    }
    CHECK(host.trade_count() == trades);
    if (host.trade_count() != trades) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %d trades, got %d\n",
                     current_row, trades, host.trade_count());
        return;
    }
    CHECK(host.get_trade(0).entry_id == "pair");
    CHECK(host.get_trade(0).exit_comment == first_exit);
    CHECK(host.get_trade(0).pnl == (std::strcmp(first_exit, "cut") == 0 ? -30'000 : -20'000));
    CHECK(host.get_trade(trades - 1).exit_comment == last_exit);
    CHECK(host.live_position_size() == 0);
}

void unbounded_limits() {
    const double infinity = std::numeric_limits<double>::infinity();
    const auto cash = [](Fixture& s, double v) { s.set_pine_risk_max_intraday_loss(v, false); };
    const auto percent = [](Fixture& s, double v) { s.set_pine_risk_max_intraday_loss(v, true); };
    const auto days = [](Fixture& s, double v) { s.set_pine_risk_max_cons_loss_days(v); };
    const auto drawdown = [](Fixture& s, double v) { s.set_pine_risk_max_drawdown(v, false); };
    const auto drawdown_percent = [](Fixture& s, double v) { s.set_pine_risk_max_drawdown(v, true); };
    trading_past_limit(cash, 15'000, source::kIntradayLossComment, "done", 2);
    trading_past_limit(percent, 1.5, source::kIntradayLossComment, "done", 2);
    trading_past_limit(days, 1, "cut", "balance", 2);
    trading_past_limit(drawdown, 50'000, "cut", source::kMaxDrawdownComment, 2);
    // Five percent of a peak of 1,000,000 are the same 50,000.
    trading_past_limit(drawdown_percent, 5, "cut", source::kMaxDrawdownComment, 2);
    trading_past_limit(cash, infinity, "cut", "done", 3);
    trading_past_limit(percent, infinity, "cut", "done", 3);
    trading_past_limit(days, infinity, "cut", "done", 3);
    trading_past_limit(drawdown, infinity, "cut", "done", 3);
    trading_past_limit(drawdown_percent, infinity, "cut", "done", 3);
}

struct Exit {
    double qty;
    std::string comment;
};
struct ReplayCase {
    const char* label;
    void (*set)(Fixture&, double);
    double limit, looser;
    std::vector<Exit> exits;
};
// Buy 2 at 40,000. At 30,000 the day has lost 2 * 10,000 = 20,000. The script
// sells one at 10,000, which makes the drawdown 2 * 30,000 = 60,000, and the
// other one bar later: three fills and one losing day. Three days later it
// sells 3 short and buys them back. Each limit changes one step of this, and
// its looser value changes none.
const std::vector<Exit> kNoLimit{{1, "cut"}, {1, "balance"}, {3, "done"}};
const ReplayCase kReplays[] = {
    {"DRAWDOWN", [](Fixture& s, double v) { s.set_pine_risk_max_drawdown(v, false); },
     50'000, 70'000, {{1, "cut"}, {1, source::kMaxDrawdownComment}}},
    {"DAILY-LOSS", [](Fixture& s, double v) { s.set_pine_risk_max_intraday_loss(v, false); },
     15'000, 70'000, {{2, source::kIntradayLossComment}, {3, "done"}}},
    {"LOSING-DAYS", [](Fixture& s, double v) { s.set_pine_risk_max_cons_loss_days(v); },
     1, 3, {{1, "cut"}, {1, "balance"}}},
    {"FILLS", [](Fixture& s, double v) {
         s.set_pine_risk_max_intraday_filled_orders(static_cast<int>(v)); },
     2, 5, {{1, "cut"}, {1, "Close Position (Max number of filled orders in one day)"}, {3, "done"}}},
    {"POSITION-SIZE", [](Fixture& s, double v) { s.set_pine_risk_max_position_size(v); },
     2, 5, {{1, "cut"}, {1, "balance"}, {2, "done"}}},
    {"LONG-ONLY", [](Fixture& s, double v) { s.set_pine_risk_direction(static_cast<int>(v)); },
     1, 0, {{1, "cut"}, {1, "balance"}}},
};

// "Exact capture/restore of the source-risk configuration (replay seam).
// Restore replaces the declarations, including empty slots" (pine_adapter.hpp).
// The first run sets a limit and then the looser one, which leaves the first. It
// takes its limits while it is prepared, or on its second bar. The replay sets
// none and puts them back there, so its limits and trades are the first run's.
// "A limit declared during preparation or calculation belongs to this run only"
// (pine_strategy_host.cpp), so the run after the replay has none.
void replayed_limit(const ReplayCase& row, bool preparing, bool second_host) {
    enum Run { First, Replay, After } run = First;
    source::PineReplayRiskConfig none, taken;
    source::PineExecutionAdapter* adapter = nullptr;
    const auto declare = [&](Fixture& s) {
        if (run != First) return;
        row.set(s, row.limit);
        row.set(s, row.looser);
    };
    const auto at_point = [&](Fixture& s) {
        if (run == First) taken = s.risk();
        if (run != Replay) return;
        if (adapter) adapter->restore_replay_risk_config(taken);
        else s.restore_risk(taken);
    };
    const auto script = [&](Fixture& s, const Bar&) {
        const int bar = s.pine_bar_index();
        if (bar == 0 && !preparing) declare(s);
        if (bar == 0) s.strategy_entry("pair", true, market_price, market_price, 2);
        if (bar == 1 && !preparing) at_point(s);
        if (bar == 2) s.strategy_close("pair", "cut", 1);
        if (bar == 3) s.strategy_close_all("balance");
        if (bar == 5) s.strategy_entry("later", false, market_price, market_price, 3);
        if (bar == 6) s.strategy_close_all("done");
        if (run == After) check_same_risk(s.risk(), none);
        else if (preparing || bar > 0) check_same_risk(s.risk(), taken);
        if (adapter && run != First) check_same_risk(adapter->capture_replay_risk_config(), s.risk());
    };
    Fixture host(script, 1'000'000), second(script, 1'000'000);
    for (Fixture* s : {&host, &second}) {
        s->set_syminfo_session("24x7");
        s->set_syminfo_timezone("UTC");
        s->prepare = [&](Fixture& self) {
            if (!preparing) return;
            declare(self);
            at_point(self);
        };
    }
    none = host.risk();
    source::PineExecutionAdapter own(second);
    if (second_host) adapter = &own;
    Fixture& replayed = second_host ? second : host;

    const double prices[] = {40'000, 40'000, 30'000, 10'000, 10'000, 10'000, 10'000, 10'000};
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i) {
        const double price = prices[i];
        const int minute = i < 5 ? i : 3 * 1440 + i - 5;
        bars.push_back({price, price, price, price, 1, kT0 + minute * kMinute});
    }
    const auto play = [&](Fixture& s, Run next, const std::vector<Exit>& exits) {
        run = next;
        s.callbacks.clear();
        s.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        check_completed(s, static_cast<int>(exits.size()));
        CHECK(s.callbacks.size() == bars.size());
        std::vector<Trade> trades;
        for (int i = 0; i < s.trade_count(); ++i) trades.push_back(s.get_trade(i));
        for (std::size_t i = 0; i < std::min(trades.size(), exits.size()); ++i) {
            CHECK(trades[i].qty == exits[i].qty);
            CHECK(trades[i].exit_comment == exits[i].comment);
        }
        return trades;
    };
    const auto first = play(host, First, row.exits);
    const auto again = play(replayed, Replay, row.exits);
    for (std::size_t i = 0; i < std::min(first.size(), again.size()); ++i) {
        CHECK(again[i].entry_bar_index == first[i].entry_bar_index);
        CHECK(again[i].exit_bar_index == first[i].exit_bar_index);
        CHECK(again[i].entry_price == first[i].entry_price);
        CHECK(again[i].exit_price == first[i].exit_price);
    }
    play(replayed, After, kNoLimit);
}

void run_row(const std::string& label, const std::function<void()>& body) {
    if (only_row && label != only_row) return;
    current_row = label.c_str();
    ++rows_run;
    const int before_checks = checks;
    const int before_failures = failures;
    try {
        body();
    } catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "EXCEPTION [%s]: %s\n", current_row, error.what());
    } catch (...) {
        ++failures;
        std::fprintf(stderr, "EXCEPTION [%s]: nonstandard exception\n", current_row);
    }
    const int body_checks = checks - before_checks;
    CHECK(body_checks > 0);
    std::printf("ROW %s: %s\n", current_row,
                failures == before_failures ? "PASS" : "FAIL");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) only_row = argv[1];
    else if (argc != 1) return 2;
    run_row("SIX-SETTERS-VALID-OFF", [] { six_setters_control(false); });
    run_row("SIX-SETTERS-VALID-PREROLL", [] { six_setters_control(true); });
    run_row("REPEATED-LOSS-SNAPSHOT", repeated_loss_snapshot);
    run_row("ALLOW-ENTRY-IN-LONG", [] { allow_entry_in_one_side(1); });
    run_row("ALLOW-ENTRY-IN-SHORT", [] { allow_entry_in_one_side(-1); });
    run_row("ALLOW-ENTRY-IN-NEITHER", allow_entry_in_neither_side);
    run_row("INTEGER-DOMAINS-UNCHANGED", integer_domain_control);
    run_row("HOST-AND-SCRIPT-LIMITS", host_and_script_limits);
    for (bool days : {false, true}) {
        const std::string name = days ? "LOSING-DAYS-" : "FILLS-";
        run_row(name + "ONE-THREE", [=] { repeated_counts(days, 1, 3, false, false); });
        run_row(name + "THREE-ONE", [=] { repeated_counts(days, 3, 1, false, false); });
        run_row(name + "EVERY-BAR", [=] { repeated_counts(days, 1, 3, true, false); });
        run_row(name + "LATER", [=] { repeated_counts(days, 3, 1, false, true); });
    }
    run_row("LOSING-DAYS-NA", missing_losing_days);
    run_row("LOSING-DAYS-BELOW-ONE", invalid_losing_days);
    run_row("FILLS-ZERO", [] { invalid_fill_count(0); });
    run_row("FILLS-NEGATIVE", [] { invalid_fill_count(-1); });
    // expectation corrected: na -> 1, because a missing count allows one filled order per day.
    run_row("FILLS-NA", [] { accepted_fill_count(na<int>(), 1); });
    run_row("FILLS-ONE", [] { accepted_fill_count(1, 1); });
    run_row("FILLS-DAILY-NA", [] { daily_fill_orders({na<int>()}); });
    run_row("FILLS-DAILY-NA-THREE", [] { daily_fill_orders({na<int>(), 3}); });
    run_row("FILLS-DAILY-THREE-NA", [] { daily_fill_orders({3, na<int>()}); });
    run_row("FILLS-DAILY-NO-CALL", [] { daily_fill_orders({}); });
    run_row("FILLS-LATER-ZERO", [] { invalid_fill_count(0, 2); });
    run_row("POSITION-SIZE-ZERO", [] { nonpositive_position_size(0.0); });
    run_row("POSITION-SIZE-NEGATIVE-ZERO", [] { nonpositive_position_size(-0.0); });
    run_row("POSITION-SIZE-NEGATIVE", [] { nonpositive_position_size(-12.5); });
    run_row("POSITION-SIZE-NA", [] { nonpositive_position_size(na<double>()); });
    run_row("POSITION-SIZE-SECOND-ZERO", [] { nonpositive_position_size(0, true); });
    run_row("POSITION-SIZE-SECOND-NEGATIVE", [] { nonpositive_position_size(-1, true); });
    run_row("POSITION-SIZE-SECOND-NA", [] { nonpositive_position_size(na<double>(), true); });
    run_row("POSITION-SIZE-NA-SNAPSHOT", missing_position_cap_snapshot);
    run_row("POSITION-SIZE-UNSET-SNAPSHOT", no_position_cap_snapshot);
    run_row("DRAWDOWN-SNAPSHOT", drawdown_snapshot);
    run_row("POSITION-SIZE-NO-CALL", no_position_cap_call);
    run_row("POSITION-SIZE-ONE-THREE", [] { repeated_position_cap(1, 3, false); });
    run_row("POSITION-SIZE-THREE-ONE", [] { repeated_position_cap(3, 1, false); });
    run_row("POSITION-SIZE-EVERY-BAR", [] { repeated_position_cap(1, 3, true); });
    run_row("POSITION-SIZE-LOWER", lower_position_cap);
    run_row("POSITION-SIZE-ACROSS-RUNS", position_cap_across_runs);
    run_row("POSITION-SIZE-RESTORE", restore_position_cap);
    run_row("TRADING-PAST-INFINITE-LIMITS", unbounded_limits);
    for (const auto& row : kReplays) {
        for (bool preparing : {false, true}) {
            for (bool second_host : {false, true}) {
                run_row(std::string("REPLAY-") + row.label + (preparing ? "-PREPARED" : "-MIDDLE")
                            + (second_host ? "-SECOND-HOST" : "-SCRIPT-HOST"),
                        [&] { replayed_limit(row, preparing, second_host); });
            }
        }
    }
    for (const auto& limit : kLimits) {
        for (const auto& value : kValues) {
            const std::string key = std::string(limit.label) + "-" + value.label;
            for (int start_bar : {-1, 0, 2}) {
                const char* phase = start_bar < 0 ? "OFF" : start_bar == 0
                    ? "SELECTED" : "EARLIER-PREROLL";
                for (bool percent : {false, true}) {
                    if (limit.limit == Limit::PositionSize && percent) continue;
                    run_row("HOST-" + key + "-" + phase + (percent ? "-PERCENT" : "-CASH"),
                            [&] { host_row(limit, value, start_bar, percent); });
                }
            }
        }
    }
    current_row = "summary";
    CHECK(rows_run > 0);
    std::printf("rows=%d checks=%d failures=%d\n", rows_run, checks, failures);
    return failures == 0 ? 0 : 1;
}
