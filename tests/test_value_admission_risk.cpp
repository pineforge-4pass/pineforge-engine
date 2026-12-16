// Authored before the producers. Only existing host/intent APIs are
// used, so the failure rows compile against the previous header closure and
// fail there because unchecked risk values are stored.
#include <pineforge/run_failure.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/source/pine_intent_state.hpp"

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
inline namespace engine_script_run_v22 {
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

    source::PineReplayRiskConfig risk() const {
        return adapter_.capture_replay_risk_config();
    }

    std::vector<std::int64_t> callbacks;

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

void check_completed(const Fixture& host) {
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    CHECK(host.last_error().empty());
    CHECK(std::strcmp(run_failure_code_of(host), "") == 0);
    CHECK(host.trade_count() == 0);
}

void host_row(const LimitCase& limit, const ValueCase& value,
              int start_bar, bool percent) {
    // expectation corrected: rejected -> accepted for positive infinity
    // in daily loss and cash drawdown.
    // These six-bar runs were re-pinned without a reading for this fixture.
    const bool unbounded = value.value == std::numeric_limits<double>::infinity()
        && (limit.limit == Limit::IntradayLoss || (limit.limit == Limit::Drawdown && !percent));
    // Recorded on TradingView (MIL reading).
    // Neither cash nor percent allows a nonpositive daily loss.
    // expectation corrected: accepted -> refused, because a daily loss must be positive.
    const bool nonpositive = limit.limit == Limit::IntradayLoss
        && std::isfinite(value.value) && value.value <= 0;
    const bool invalid = (value.invalid && !unbounded) || nonpositive;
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
    if (nonpositive) {
        CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
        CHECK(std::strcmp(run_failure_code_of(host), "pine_invalid_argument") == 0);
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
            self.set_pine_risk_max_intraday_filled_orders(value);
            const auto risk = self.risk();
            // Measured 2026-12-16: every allow_entry_in call narrows the allowed sides
            // and a later call gives none back. Across bars: derived (the kept set; the
            // measured scripts repeat the same calls every bar, so a per-bar restart is
            // not ruled out).
            const bool short_only = self.pine_bar_index() == 0 && value <= 0;
            CHECK(risk.direction == (short_only ? -1 : 2));
            CHECK(risk.cap_configuration.limit == value);
        }
        // expectation corrected: zero and negative day counts are rejected;
        // only the other two setters accept the whole integer domain.
        // These six-bar rejections were re-pinned without a reading for this fixture.
        for (int value : {1, std::numeric_limits<int>::max()}) {
            self.set_pine_risk_max_cons_loss_days(value);
            CHECK(self.risk().max_cons_loss_days == value);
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
        CHECK(std::strcmp(run_failure_args_of(host),
            R"({"argument":"count","function":"strategy.risk.max_cons_loss_days","rule":"must_be_positive"})") == 0);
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
    trading_past_limit(cash, 15'000, source::kIntradayLossComment, "done", 2);
    trading_past_limit(percent, 1.5, source::kIntradayLossComment, "done", 2);
    trading_past_limit(days, 1, "cut", "balance", 2);
    trading_past_limit(drawdown, 50'000, "cut", source::kMaxDrawdownComment, 2);
    trading_past_limit(cash, infinity, "cut", "done", 3);
    trading_past_limit(percent, infinity, "cut", "done", 3);
    trading_past_limit(days, infinity, "cut", "done", 3);
    trading_past_limit(drawdown, infinity, "cut", "done", 3);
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
    run_row("ALLOW-ENTRY-IN-LONG", [] { allow_entry_in_one_side(1); });
    run_row("ALLOW-ENTRY-IN-SHORT", [] { allow_entry_in_one_side(-1); });
    run_row("ALLOW-ENTRY-IN-NEITHER", allow_entry_in_neither_side);
    run_row("INTEGER-DOMAINS-UNCHANGED", integer_domain_control);
    run_row("LOSING-DAYS-NA", missing_losing_days);
    run_row("LOSING-DAYS-BELOW-ONE", invalid_losing_days);
    run_row("TRADING-PAST-INFINITE-LIMITS", unbounded_limits);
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
