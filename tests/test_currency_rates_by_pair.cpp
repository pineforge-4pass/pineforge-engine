// Rates between two currencies, handed in by their pair with
// strategy_set_currency_rate_series, and everything that reads them: the
// script's conversions, a request in a wanted currency and the broker's money.
//
// The rule stands in pine_strategy_host.hpp: the pair as the call names it,
// else the same pair turned round, whose rate divides. Two pairs never make a
// third. Rates and prices are made up; the arithmetic stands beside each
// expected value.

// Include order is load-bearing: pineforge.h BEFORE engine.hpp keeps the
// per-strategy declarations visible (engine.hpp defines PINEFORGE_NO_STRATEGY_DECLS).
#include <pineforge/pineforge.h>
#include <pineforge/checked_settings.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/memory_plan.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/selected_window.h>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace pineforge;
using Direction = source::PineStrategyHost::CurrencyConversionDirection;

int checks = 0;
int failures = 0;
const char* scenario = "";

#define CHECK(expression)                                                      \
    do {                                                                       \
        ++checks;                                                              \
        if (!(expression)) {                                                   \
            ++failures;                                                        \
            std::fprintf(stderr, "FAIL [%s] line %d: %s\n", scenario,          \
                         __LINE__, #expression);                               \
        }                                                                      \
    } while (0)

constexpr std::int64_t kStart = INT64_C(1704067200000);  // 2024-01-01T00:00:00Z
constexpr std::int64_t kHour = INT64_C(3600000);
const double kNaN = std::numeric_limits<double>::quiet_NaN();
const char kCode[] = "currency_conversion_rate_unavailable";

// The account's currency in the module's receipt. Empty: the module has none.
std::string declared;

struct Rate {
    std::int64_t from_ms;
    double value;
};

// An order is 10 percent of an equity of 10000 at a price of 100, so it has
// 10 units at a rate of 1 and 10 / rate units at any other.
class Host final : public source::PineStrategyHost {
public:
    std::function<void(Host&, const Bar&)> on_chart, on_request;
    std::string requested_tf;
    bool own_symbol = false, lookahead = false;  // of a request that names a timeframe

    explicit Host(const char* chart_code) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10.0;
        configure_pine_strategy(config);
        qty_step_ = 0.0001;
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        CHECK(strategy_set_syminfo_string(handle(), "currency", chart_code) == 0);
    }

    pf_strategy_t handle() { return static_cast<BacktestEngine*>(this); }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!on_request) return;
        if (requested_tf.empty())
            register_security_eval(0, input_tf_, input_tf_, false, false);
        else if (own_symbol)
            register_security_eval(0, requested_tf, input_tf_, lookahead, false);
        else
            register_security_eval(0, "SYN:ONE", requested_tf, input_tf_, lookahead, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { on_request(*this, bar); }
    void on_source_bar(const Bar& bar) override {
        if (on_chart) on_chart(*this, bar);
    }
};

int hand_in(Host& host, const char* from, const char* to, const std::vector<Rate>& rates) {
    std::vector<std::int64_t> times;
    std::vector<double> values;
    for (const Rate& rate : rates) {
        times.push_back(rate.from_ms);
        values.push_back(rate.value);
    }
    return strategy_set_currency_rate_series(host.handle(), from, to, times.data(),
                                             values.data(),
                                             static_cast<std::int64_t>(times.size()));
}

int take_out(Host& host, const char* from, const char* to) {
    return strategy_set_currency_rate_series(host.handle(), from, to, nullptr, nullptr, 0);
}

std::vector<Bar> chart(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100.0, 100.0, 100.0, 100.0, 1000.0, kStart + i * kHour});
    return bars;
}

void run(Host& host, int count) {
    const auto bars = chart(count);
    host.run(bars.data(), count, "60", "60");
}

void completes(Host& host, int count) {
    run(host, count);
    CHECK(host.last_run_status() == 0);
    CHECK(host.last_error().empty());
}

// The symbol of the request: bars of `hours` hours, quoted in `code`.
void request(Host& host, const char* code, int hours, int count) {
    std::vector<pf_bar_t> bars;
    std::vector<std::int64_t> closes;
    for (int i = 0; i < count; ++i) {
        const std::int64_t open = kStart + i * hours * kHour;
        bars.push_back({64.0, 80.0, 48.0, 72.0, 1000.0, open});
        closes.push_back(open + hours * kHour);
    }
    host.requested_tf = std::to_string(60 * hours);
    CHECK(strategy_set_symbol_feed(host.handle(), "SYN:ONE", host.requested_tf.c_str(),
                                   bars.data(), closes.data(), count) == 0);
    CHECK(strategy_set_symbol_facts(host.handle(), "SYN:ONE", "valid", "true") == 0);
    CHECK(strategy_set_symbol_facts(host.handle(), "SYN:ONE", "currency", code) == 0);
}

bool same(const std::vector<double>& got, const std::vector<double>& want) {
    bool equal = got.size() == want.size();
    for (std::size_t i = 0; equal && i < want.size(); ++i)
        equal = std::isnan(want[i]) ? std::isnan(got[i]) : std::fabs(got[i] - want[i]) < 1e-9;
    if (!equal) {
        std::fprintf(stderr, "  got");
        for (const double value : got) std::fprintf(stderr, " %.17g", value);
        std::fprintf(stderr, "\n");
    }
    return equal;
}

// One request.currency_rate: the number, or the code and text of its refusal.
struct Answer {
    double value = kNaN;
    std::string code, text;
};

Answer ask(Host& host, const char* from, const char* to, std::int64_t at_ms) {
    Answer answer;
    try {
        answer.value = host.request_currency_rate(from, to, "USD", at_ms);
    } catch (const std::exception& error) {
        answer.code = run_failure_code_name(classify_run_failure(error).code);
        answer.text = error.what();
    }
    return answer;
}

std::string warnings(Host& host) {
    const char* text = strategy_get_run_warnings(host.handle());
    return text ? text : "";
}

std::string warning(const char* function, const char* reason, const char* from, const char* to,
                    const char* account, const char* symbol) {
    return std::string("[{\"args\":{\"account_currency\":\"") + account + "\",\"from\":\"" + from
        + "\",\"function\":\"" + function + "\",\"reason\":\"" + reason
        + "\",\"symbol_currency\":\"" + symbol + "\",\"time_ms\":" + std::to_string(kStart)
        + ",\"to\":\"" + to + "\"},\"code\":\"" + kCode + "\"}]";
}

// ---- the question itself -------------------------------------------------------

void a_pair_answers_at_its_time() {
    Host host("USD");
    CHECK(hand_in(host, "EUR", "JPY", {{kStart, 160.0}, {kStart + kHour, 165.0}}) == 0);
    CHECK(ask(host, "EUR", "JPY", kStart).value == 160.0);
    CHECK(ask(host, "EUR", "JPY", kStart + kHour - 1).value == 160.0);
    CHECK(ask(host, "EUR", "JPY", kStart + kHour).value == 165.0);
    // Turned round, one yen is 1 / 160 of a euro.
    CHECK(ask(host, "JPY", "EUR", kStart).value == 1.0 / 160.0);
    // Ahead of its first time the pair has no rate, in neither direction.
    for (const bool turned : {false, true}) {
        const Answer early = turned ? ask(host, "JPY", "EUR", kStart - 1)
                                    : ask(host, "EUR", "JPY", kStart - 1);
        CHECK(early.code == kCode);
        CHECK(early.text.find("the host supplied no rate in effect at that time")
              != std::string::npos);
    }
}

void each_direction_is_read_under_its_own_name() {
    Host host("USD");
    CHECK(hand_in(host, "EUR", "USD", {{kStart, 1.25}}) == 0);
    CHECK(ask(host, "USD", "EUR", kStart).value == 0.8);  // 1 / 1.25
    CHECK(hand_in(host, "USD", "EUR", {{kStart, 0.75}}) == 0);
    CHECK(ask(host, "USD", "EUR", kStart).value == 0.75);
    CHECK(ask(host, "EUR", "USD", kStart).value == 1.25);
}

// EUR to USD times USD to JPY would be 1.25 * 128 = 160. On TradingView a pair
// of two other currencies has a rate of its own, and no product fits it.
void two_pairs_never_make_a_third() {
    Host host("USD");
    CHECK(hand_in(host, "EUR", "USD", {{kStart, 1.25}}) == 0);
    CHECK(hand_in(host, "USD", "JPY", {{kStart, 128.0}}) == 0);
    const Answer missing = ask(host, "EUR", "JPY", kStart);
    CHECK(missing.code == kCode);
    CHECK(missing.text
          == "request.currency_rate: no account-currency conversion rate for \"EUR\" to \"JPY\" "
             "at time 1704067200000 (symbol currency \"USD\", account currency \"USD\"): the "
             "host supplied no rate for this pair; strategy_set_currency_rate_series takes the "
             "rates of a pair, and the programs read them as currency_rates");

    // Told to ignore it, the request gives na and the run says so once.
    std::vector<double> seen;
    host.on_chart = [&seen](Host& self, const Bar& bar) {
        seen.push_back(self.request_currency_rate("EUR", "JPY", "USD", bar.timestamp, true));
    };
    completes(host, 2);
    CHECK(same(seen, {kNaN, kNaN}));
    CHECK(warnings(host)
          == warning("currency_rate", "unsupported_pair", "EUR", "JPY", "USD", "USD"));
}

void the_same_pair_again_replaces_its_rates() {
    Host host("USD");
    CHECK(hand_in(host, "EUR", "JPY", {{kStart, 160.0}, {kStart + kHour, 165.0}}) == 0);
    CHECK(hand_in(host, "EUR", "JPY", {{kStart, 150.0}}) == 0);
    CHECK(ask(host, "EUR", "JPY", kStart + kHour).value == 150.0);
    CHECK(take_out(host, "EUR", "JPY") == 0);
    CHECK(ask(host, "EUR", "JPY", kStart).code == kCode);
    CHECK(take_out(host, "EUR", "JPY") == 0);  // nothing there is no error
}

void a_refused_pair_changes_nothing() {
    Host host("USD");
    CHECK(hand_in(host, "EUR", "JPY", {{kStart, 160.0}}) == 0);
    const std::int64_t time = kStart;
    const double rate = 150.0;
    const auto refused = [&](const char* from, const char* to, const std::int64_t* times,
                             const double* rates, std::int64_t count) {
        CHECK(strategy_set_currency_rate_series(host.handle(), from, to, times, rates, count)
              == -1);
        CHECK(ask(host, "EUR", "JPY", kStart).value == 160.0);
    };
    for (const double bad : {0.0, -1.0, kNaN, std::numeric_limits<double>::infinity()})
        CHECK(hand_in(host, "EUR", "JPY", {{kStart, bad}}) == -1);
    CHECK(hand_in(host, "EUR", "JPY", {{kStart, 1.0}, {kStart, 2.0}}) == -1);
    CHECK(hand_in(host, "EUR", "JPY", {{kStart + 1, 1.0}, {kStart, 2.0}}) == -1);
    refused("EUR", "JPY", nullptr, &rate, 1);
    refused("EUR", "JPY", &time, nullptr, 1);
    refused("EUR", "JPY", &time, &rate, -1);
    refused("EUR", "EUR", &time, &rate, 1);
    refused(nullptr, "JPY", &time, &rate, 1);
    refused("EUR", nullptr, &time, &rate, 1);
    const std::string long_code(33, 'A');
    for (const char* bad : {"", "NONE", "E R", "EUR/JPY", long_code.c_str()}) {
        refused(bad, "JPY", &time, &rate, 1);
        refused("EUR", bad, &time, &rate, 1);
    }

    // A host with no source layer keeps no pairs.
    struct Bare final : NativeStrategyHost {
        void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
    } bare;
    CHECK(strategy_set_currency_rate_series(static_cast<BacktestEngine*>(&bare), "EUR", "JPY",
                                            &time, &rate, 1) == -1);
}

// ---- the script's conversions --------------------------------------------------

// Generated code asks for the rate and calls the helper where there is none.
void the_chart_converts_at_its_pair() {
    declared = "EUR";
    Host host("GBP");
    CHECK(hand_in(host, "GBP", "EUR", {{kStart + kHour, 2.0}, {kStart + 3 * kHour, 4.0}}) == 0);
    std::vector<double> to_account, to_symbol;
    std::vector<bool> has_rate;
    host.on_chart = [&](Host& self, const Bar& bar) {
        const bool rate = self.has_account_currency_fx_at(bar.timestamp);
        has_rate.push_back(rate);
        to_account.push_back(
            rate ? self.strategy_convert_to_account(1000.0, "EUR", bar.timestamp)
                 : self.strategy_convert_identity_or_warn(1000.0, Direction::to_account, 0, "EUR",
                                                          bar.timestamp));
        to_symbol.push_back(self.strategy_convert_identity_or_warn(
            1000.0, Direction::to_symbol, 1, "EUR", bar.timestamp));
    };
    completes(host, 5);
    CHECK((has_rate == std::vector<bool>{false, true, true, true, true}));
    CHECK(same(to_account, {kNaN, 2000.0, 2000.0, 4000.0, 4000.0}));  // 1000 * 2, 1000 * 4
    CHECK(same(to_symbol, {kNaN, 500.0, 500.0, 250.0, 250.0}));       // 1000 / 2, 1000 / 4
}

// A chart in USD, an account in EUR, a request of a symbol in JPY: one yen is
// 1 / 128 = 0.0078125 euros.
void a_request_of_a_symbol_in_a_third_currency() {
    declared = "EUR";
    std::vector<double> seen;
    const auto convert = [&seen](Host& self, const Bar& bar) {
        CHECK(self.chart_currency() == "USD");
        seen = {self.strategy_convert_to_account(1600.0, "EUR", bar.timestamp),
                self.strategy_convert_to_symbol(12.5, "EUR", bar.timestamp),
                self.strategy_convert_identity_or_warn(1600.0, Direction::to_account, 0, "EUR",
                                                       bar.timestamp),
                self.strategy_convert_identity_or_warn(12.5, Direction::to_symbol, 1, "EUR",
                                                       bar.timestamp)};
    };
    // 1600 / 128 = 12.5 euros, and back 12.5 * 128 = 1600 yen.
    const std::vector<double> want{12.5, 1600.0, 12.5, 1600.0};
    for (const bool turned : {false, true}) {
        Host host("USD");
        request(host, "JPY", 1, 2);
        host.on_request = convert;
        CHECK((turned ? hand_in(host, "EUR", "JPY", {{kStart, 128.0}})
                      : hand_in(host, "JPY", "EUR", {{kStart, 0.0078125}})) == 0);
        // The account's own money needs its pair, too, or the run warns of that
        // (account_currency_rate_missing).
        CHECK(hand_in(host, "USD", "EUR", {{kStart, 0.5}}) == 0);
        seen.clear();
        completes(host, 2);
        CHECK(same(seen, want));
        CHECK(warnings(host) == "[]");
    }

    // The chart's own pair doesn't answer for the yen: the amount comes back.
    Host other("USD");
    request(other, "JPY", 1, 2);
    CHECK(hand_in(other, "USD", "EUR", {{kStart, 0.5}}) == 0);
    other.on_request = [&seen](Host& self, const Bar& bar) {
        seen = {self.strategy_convert_identity_or_warn(1600.0, Direction::to_account, 0, "EUR",
                                                       bar.timestamp)};
    };
    completes(other, 2);
    CHECK(same(seen, {1600.0}));
    CHECK(warnings(other)
          == warning("convert_to_account", "unsupported_pair", "JPY", "EUR", "EUR", "JPY"));
}

// ---- a rate that a request's expression asks for ---------------------------------

// A request of bars of two hours in yen, of the chart's symbol or of another one.
void request_in_yen(Host& host, bool own_symbol) {
    host.own_symbol = own_symbol;
    if (own_symbol) host.requested_tf = "120";
    else request(host, "JPY", 2, 2);
}

// Every hour has a rate of its own. The rate is the one in effect at the bar's time, and that is
// the opening of the requested bar, not of the chart bar that shows it: without lookahead this is
// the last one of the two, and with it nothing comes from the hour behind the first.
void a_rate_in_a_request_is_that_of_the_requested_bars_opening() {
    for (const bool own_symbol : {false, true}) {
        for (const bool lookahead : {false, true}) {
            declared = "EUR";
            Host host("JPY");
            request_in_yen(host, own_symbol);
            host.lookahead = lookahead;
            CHECK(hand_in(host, "JPY", "EUR", {{kStart, 0.5}, {kStart + kHour, 0.25},
                                               {kStart + 2 * kHour, 2.0},
                                               {kStart + 3 * kHour, 4.0}}) == 0);
            std::vector<std::int64_t> opens;
            host.on_request = [&opens](Host& self, const Bar& bar) {
                opens.push_back(bar.timestamp);
                const double rate = bar.timestamp == kStart ? 0.5 : 2.0;
                CHECK(self.request_currency_rate("JPY", "EUR", "EUR", bar.timestamp) == rate);
                CHECK(self.strategy_convert_identity_or_warn(10.0, Direction::to_account, 0, "EUR",
                                                             bar.timestamp) == 10.0 * rate);
            };
            completes(host, 4);
            CHECK(!opens.empty() && opens.front() == kStart
                  && opens.back() == kStart + 2 * kHour);
            CHECK(warnings(host) == "[]");
        }
    }
}

// A function can make a request while the script runs and ask for the rate beside it. Only the rate
// in the request's expression goes by the requested bar.
void a_rate_beside_a_request_made_during_the_run_is_the_charts() {
    declared = "EUR";
    Host host("JPY");
    CHECK(hand_in(host, "JPY", "EUR", {{kStart, 0.5}, {kStart + kHour, 0.25},
                                       {kStart + 2 * kHour, 2.0}, {kStart + 3 * kHour, 4.0}})
          == 0);
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    std::vector<double> inside, beside;
    host.on_chart = [&](Host& self, const Bar& bar) {
        if (!cursor) cursor.emplace(self.make_runtime_security_cursor("120", false, false, false));
        const auto index = static_cast<std::uint64_t>(self.pine_bar_index());
        const auto ask_into = [&self](std::vector<double>& rates, const Bar& asked) {
            rates.push_back(self.request_currency_rate("JPY", "EUR", "EUR", asked.timestamp));
        };
        ask_into(beside, bar);
        cursor->feed({bar, index, index + 1},
                     [&](const Bar& requested, bool) { ask_into(inside, requested); }, [] {});
        ask_into(beside, bar);
    };
    completes(host, 4);
    CHECK(same(inside, {0.5, 2.0}));
    CHECK(same(beside, {0.5, 0.5, 0.25, 0.25, 2.0, 2.0, 4.0, 4.0}));
}

// The rates begin with the second hour, inside the first requested bar. That bar has none, as its
// prices have none in a request with a currency, and the run goes on.
void a_requested_bar_that_opens_before_the_rates_has_none() {
    for (const bool own_symbol : {false, true}) {
        declared = "EUR";
        Host host("JPY");
        request_in_yen(host, own_symbol);
        CHECK(hand_in(host, "JPY", "EUR", {{kStart + kHour, 2.0}}) == 0);
        std::vector<std::int64_t> opens;
        host.on_request = [&opens](Host& self, const Bar& bar) {
            opens.push_back(bar.timestamp);
            const double rate = self.request_currency_rate("JPY", "EUR", "EUR", bar.timestamp);
            CHECK(bar.timestamp == kStart ? std::isnan(rate) : rate == 2.0);
        };
        completes(host, 4);
        CHECK(!opens.empty() && opens.front() == kStart && opens.back() == kStart + 2 * kHour);
        CHECK(warnings(host)
              == warning("currency_rate", "rate_unavailable", "JPY", "EUR", "EUR", "JPY"));
    }
}

// ---- a request in a wanted currency --------------------------------------------

bool prices(const Bar& bar, double open, double high, double low, double close) {
    return same({bar.open, bar.high, bar.low, bar.close}, {open, high, low, close});
}

// Every hour has a rate of its own, and a bar of two hours arrives on its
// second one. TradingView converts it at the rate that stood when it opened.
void a_requested_bar_takes_the_rate_of_its_own_opening() {
    declared = "USD";
    Host host("USD");
    request(host, "JPY", 2, 2);
    CHECK(hand_in(host, "JPY", "EUR", {{kStart, 0.5}, {kStart + kHour, 0.25},
                                       {kStart + 2 * kHour, 2.0}, {kStart + 3 * kHour, 4.0}})
          == 0);
    std::vector<Bar> seen;
    host.on_request = [&seen](Host& self, const Bar& bar) {
        seen.push_back(self.request_bar_in_currency(bar, "EUR", "USD"));
    };
    completes(host, 4);
    CHECK(seen.size() == 2);
    if (seen.size() != 2) return;
    CHECK(prices(seen[0], 32.0, 40.0, 24.0, 36.0));     // 64, 80, 48, 72 at 0.5
    CHECK(prices(seen[1], 128.0, 160.0, 96.0, 144.0));  // the same at 2
    for (int i = 0; i < 2; ++i) {
        CHECK(seen[i].timestamp == kStart + 2 * i * kHour);
        CHECK(seen[i].volume == 1000.0);
    }
    CHECK(warnings(host) == "[]");
}

void converted_true_range(bool runtime, bool other_symbol) {
    constexpr auto day = 24 * kHour;
    const auto start = kStart + day;
    const pf_selected_window_config_v1 window{sizeof window, 1, start, kStart + 5 * day};
    std::vector<Bar> bars;
    std::vector<std::int64_t> ends;
    for (int i = 0; i < 5; ++i) {
        bars.push_back({64, 80, 48, 72, 1000, kStart + i * day});
        ends.push_back(kStart + (i + 1) * day);
    }
    declared = other_symbol ? "USD" : "JPY";
    Host host(declared.c_str());
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    CHECK(strategy_set_selected_window_v1(host.handle(), &window) == 0);
    if (other_symbol) {
        host.requested_tf = "1D";
        CHECK(host.set_symbol_feed("SYN:ONE", "1D", bars.data(), ends.data(), 5));
        CHECK(strategy_set_symbol_facts(host.handle(), "SYN:ONE", "valid", "true") == 0);
        CHECK(strategy_set_symbol_facts(host.handle(), "SYN:ONE", "currency", "JPY") == 0);
    }
    CHECK(hand_in(host, "JPY", "EUR", {{kStart, 0.5}, {start, 0.25}, {start + day, 2},
                                       {start + 2 * day, 0.5}, {start + 3 * day, 0.125}}) == 0);

    Series<double> close(2);
    ta::TR tr(true), sparse(true);
    ta::ATR atr(3);
    std::vector<double> gaps, ranges, averages, after_skip;
    const auto read = [&](Host& self, const Bar& raw) {
        const auto bar = self.request_bar_in_currency(raw, "EUR", declared);
        close.push(bar.close);
        CHECK(same({ta::previous_bar_close()}, {close[1]}));
        if (other_symbol) CHECK(same({self.prev_chart_close()}, {close[1]}));
        if (bar.timestamp < start) return;  // Only close[1] warms up before the range.
        gaps.push_back(bar.high - close[1]);
        ranges.push_back(tr.compute(bar.high, bar.low, bar.close));
        averages.push_back(atr.compute(bar.high, bar.low, bar.close));
        if (bar.timestamp != start + day)
            after_skip.push_back(sparse.compute(bar.high, bar.low, bar.close));
    };
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    if (runtime) {
        host.on_chart = [&](Host& self, const Bar& bar) {
            if (!cursor) cursor.emplace(self.make_runtime_security_cursor(
                other_symbol ? "SYN:ONE" : "", "1D", false, false, false));
            const auto index = static_cast<std::uint64_t>(self.pine_bar_index());
            cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool) {
                source::PineRuntimeSecurityScope context(self, *cursor);
                read(self, requested);
            }, [] {});
        };
    } else {
        host.on_request = read;
    }
    host.run(bars.data(), 5, "1D", "1D");
    CHECK(host.last_run_status() == 0);
    // High, low, close: (40,24,36) before the range, then (20,12,18),
    // (160,96,144), (40,24,36), (10,6,9). Each range spans the prior close.
    CHECK(same(gaps, {20 - 36, 160 - 18, 40 - 144, 10 - 36}));
    CHECK(same(ranges, {36 - 12, 160 - 18, 144 - 24, 36 - 6}));
    const double seed = (24 + 142 + 120) / 3.0;
    CHECK(same(averages, {kNaN, kNaN, seed, (30 + 2 * seed) / 3}));
    CHECK(same(after_skip, {24, 120, 30}));  // The skipped bar still closed at 144.
}

void recalculating_a_converted_bar_keeps_its_predecessor() {
    Host host("USD");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    CHECK(hand_in(host, "USD", "EUR", {{kStart, 0.5}, {kStart + 3 * kHour, 2}}) == 0);
    const auto bars = chart(6);
    host.run(bars.data(), 6, "60", "360");
    CHECK(host.last_run_status() == 0);
    auto cursor = host.make_runtime_security_cursor("180", true, false, false);
    std::vector<double> before;
    for (std::uint64_t i = 0; i < bars.size(); ++i) {
        Bar input = bars[i];
        input.high = input.close = 100.0 + i;
        cursor.feed({input, i, i + 1}, [&](const Bar& raw, bool) {
            (void)host.request_bar_in_currency(raw, "EUR", "USD");
            before.push_back(ta::previous_bar_close());
        }, [] {});
    }
    // Two updates and a final close per bar. Only the last close, 102 * 0.5,
    // becomes the predecessor of all three calculations of the next bar.
    CHECK(same(before, {kNaN, kNaN, kNaN, 51, 51, 51}));
}

void a_requested_bar_ahead_of_the_first_rate_is_na() {
    declared = "USD";
    Host host("USD");
    request(host, "JPY", 1, 2);
    CHECK(hand_in(host, "EUR", "JPY", {{kStart + kHour, 2.0}}) == 0);
    std::vector<Bar> seen;
    host.on_request = [&seen](Host& self, const Bar& bar) {
        seen.push_back(self.request_bar_in_currency(bar, "EUR", "USD"));
        // The first bar has no predecessor. The second follows a bar with no rate.
        CHECK(std::isnan(ta::previous_bar_close()));
        if (seen.size() == 2) {
            const auto& priced = seen.back();
            ta::TR tr(true);
            CHECK(tr.compute(priced.high, priced.low, priced.close) == 40 - 24);
        }
    };
    completes(host, 2);
    CHECK(seen.size() == 2);
    if (seen.size() != 2) return;
    CHECK(prices(seen[0], kNaN, kNaN, kNaN, kNaN));
    CHECK(seen[0].timestamp == kStart && seen[0].volume == 1000.0);
    CHECK(prices(seen[1], 32.0, 40.0, 24.0, 36.0));  // 64, 80, 48, 72 divided by 2
    CHECK(warnings(host)
          == warning("currency_rate", "rate_unavailable", "JPY", "EUR", "USD", "JPY"));
}

void a_requested_bar_without_a_pair_stops_the_run() {
    declared = "USD";
    Host host("USD");
    request(host, "JPY", 1, 2);
    host.on_request = [](Host& self, const Bar& bar) {
        (void)self.request_bar_in_currency(bar, "EUR", "USD");
    };
    run(host, 2);
    CHECK(host.last_run_status() == 1);
    CHECK(std::string(strategy_get_last_error_code(host.handle())) == kCode);
    CHECK(host.last_error()
          == "request.security: no account-currency conversion rate for \"JPY\" to \"EUR\" at "
             "time 1704067200000 (symbol currency \"JPY\", account currency \"USD\"): the host "
             "supplied no rate for this pair; strategy_set_currency_rate_series takes the rates "
             "of a pair, and the programs read them as currency_rates");
}

void a_requested_bar_in_its_own_currency_needs_no_rate() {
    declared = "USD";
    for (const char* wanted : {"", "NONE", "JPY"}) {
        Host host("USD");
        request(host, "JPY", 1, 1);
        std::vector<Bar> seen;
        host.on_request = [&seen, wanted](Host& self, const Bar& bar) {
            seen.push_back(self.request_bar_in_currency(bar, wanted, "USD"));
        };
        completes(host, 1);
        CHECK(seen.size() == 1 && prices(seen[0], 64.0, 80.0, 48.0, 72.0));
        CHECK(warnings(host) == "[]");
    }
}

// ---- the broker's money --------------------------------------------------------

// Turns the position on every bar, so closed trade i has the size of the order
// sent on bar i. Six bars close four trades.
std::vector<double> sizes(Host& host) {
    int calculation = 0;
    host.on_chart = [&calculation](Host& self, const Bar&) {
        const bool is_long = calculation++ % 2 == 0;
        self.strategy_entry(is_long ? "L" : "S", is_long);
    };
    completes(host, 6);
    host.on_chart = nullptr;
    std::vector<double> units;
    for (int i = 0; i < host.trade_count(); ++i) units.push_back(host.get_trade(i).qty);
    return units;
}

// The rate counts as 1 on the first bar, as it does ahead of a series without
// names. It is 2 from the second bar on and 4 from the fourth.
void the_account_reads_its_pair() {
    const std::vector<Rate> direct{{kStart + kHour, 2.0}, {kStart + 3 * kHour, 4.0}};
    const std::vector<Rate> turned{{kStart + kHour, 0.5}, {kStart + 3 * kHour, 0.25}};
    const std::vector<double> converted{10.0, 5.0, 5.0, 2.5}, plain(4, 10.0);
    const struct {
        const char* name;
        const char* account;
        std::function<bool(Host&)> rates;
        std::vector<double> units;
    } rows[] = {
        {"a series without names", "EUR", [&](Host& host) {
             const std::int64_t times[] = {direct[0].from_ms, direct[1].from_ms};
             const double values[] = {direct[0].value, direct[1].value};
             return strategy_set_account_currency_fx_series(host.handle(), times, values, 2) == 0;
         }, converted},
        {"the pair", "EUR", [&](Host& host) {
             return hand_in(host, "GBP", "EUR", direct) == 0;
         }, converted},
        {"the pair turned round", "EUR", [&](Host& host) {
             return hand_in(host, "EUR", "GBP", turned) == 0;
         }, converted},
        {"both directions", "EUR", [&](Host& host) {
             return hand_in(host, "EUR", "GBP", {{kStart, 8.0}}) == 0
                 && hand_in(host, "GBP", "EUR", direct) == 0;
         }, converted},
        {"a rate without names goes first", "EUR", [&](Host& host) {
             return hand_in(host, "GBP", "EUR", direct) == 0
                 && strategy_set_account_currency_fx_scalar(host.handle(), 2.0) == 0;
         }, std::vector<double>(4, 5.0)},  // 10 / 2
        {"two other pairs", "EUR", [&](Host& host) {
             return hand_in(host, "GBP", "USD", direct) == 0
                 && hand_in(host, "USD", "EUR", direct) == 0;
         }, plain},
        {"an account in the chart's currency", "GBP", [&](Host& host) {
             return hand_in(host, "GBP", "EUR", direct) == 0;
         }, plain},
        {"a script that declares none", "NONE", [&](Host& host) {
             return hand_in(host, "GBP", "EUR", direct) == 0;
         }, plain},
        {"a module without a receipt", "", [&](Host& host) {
             return hand_in(host, "GBP", "EUR", direct) == 0;
         }, plain},
    };
    for (const auto& row : rows) {
        scenario = row.name;
        declared = row.account;
        Host host("GBP");
        CHECK(row.rates(host));
        CHECK(same(sizes(host), row.units));
    }
}

void a_pair_stays_for_the_next_run() {
    declared = "EUR";
    Host host("GBP");
    CHECK(hand_in(host, "GBP", "EUR", {{kStart, 2.0}}) == 0);
    CHECK(same(sizes(host), std::vector<double>(4, 5.0)));   // 10 / 2
    CHECK(same(sizes(host), std::vector<double>(4, 5.0)));
    // The caller's own series goes before it, and gives way when it is cleared.
    const std::int64_t time = kStart;
    const double rate = 4.0;
    CHECK(strategy_set_account_currency_fx_series(host.handle(), &time, &rate, 1) == 0);
    CHECK(same(sizes(host), std::vector<double>(4, 2.5)));   // 10 / 4
    CHECK(strategy_set_account_currency_fx_series(host.handle(), nullptr, nullptr, 0) == 0);
    CHECK(same(sizes(host), std::vector<double>(4, 5.0)));
    CHECK(take_out(host, "GBP", "EUR") == 0);
    CHECK(same(sizes(host), std::vector<double>(4, 10.0)));
}

// Asked before a run: does the account have a rate at this time?
void the_account_rate_is_known_ahead_of_a_run() {
    const auto known = [](const char* account, const char* from, const char* to) {
        declared = account;
        Host host("GBP");
        CHECK(!host.has_account_currency_fx_at(kStart));
        CHECK(hand_in(host, from, to, {{kStart, 2.0}}) == 0);
        CHECK(!host.has_account_currency_fx_at(kStart - 1));
        return host.has_account_currency_fx_at(kStart);
    };
    CHECK(known("EUR", "GBP", "EUR"));
    CHECK(known("EUR", "EUR", "GBP"));
    CHECK(!known("EUR", "GBP", "USD"));
    CHECK(!known("GBP", "GBP", "EUR"));
    CHECK(!known("", "GBP", "EUR"));
}

// ---- live runs, the run's hash and its memory ----------------------------------

pf_bar_t live_bar(int i) { return {100.0, 100.0, 100.0, 100.0, 1000.0, kStart + i * kHour}; }

void a_live_run_reads_the_pairs_it_began_with() {
    declared = "EUR";
    Host host("GBP");
    CHECK(hand_in(host, "GBP", "EUR", {{kStart, 2.0}, {kStart + 2 * kHour, 4.0}}) == 0);
    std::vector<double> seen;
    host.on_chart = [&seen](Host& self, const Bar& bar) {
        seen.push_back(self.strategy_convert_to_account(1000.0, "EUR", bar.timestamp));
    };
    const pf_bar_t first = live_bar(0);
    CHECK(strategy_stream_begin(host.handle(), &first, 1, "60", "60") == 0);
    CHECK(hand_in(host, "GBP", "EUR", {{kStart, 8.0}}) == -1);
    for (int i = 1; i < 4; ++i) {
        const pf_bar_t bar = live_bar(i);
        CHECK(strategy_stream_push_bar(host.handle(), &bar) == 0);
    }
    CHECK(strategy_stream_end(host.handle(), 0) == 0);
    CHECK(host.last_error().empty());
    CHECK(same(seen, {2000.0, 2000.0, 4000.0, 4000.0}));  // 1000 * 2, 1000 * 4

    // Trades are refused while the broker reads a pair, and taken beside a pair
    // that only the script reads.
    for (const bool broker : {true, false}) {
        Host live("GBP");
        CHECK((broker ? hand_in(live, "GBP", "EUR", {{kStart, 2.0}})
                      : hand_in(live, "USD", "JPY", {{kStart, 128.0}})) == 0);
        CHECK(strategy_stream_begin(live.handle(), &first, 1, "60", "60") == 0);
        pf_trade_tick_t tick{};
        tick.timestamp = kStart + kHour + 10;
        tick.sequence = 1;
        tick.price = 100.0;
        tick.quantity = 1.0;
        CHECK((strategy_stream_push_tick(live.handle(), &tick) == 0) == !broker);
    }
}

void the_pairs_are_part_of_the_state_hash() {
    declared = "GBP";
    const auto hash = [](const std::function<void(Host&)>& rates) {
        Host host("GBP");
        rates(host);
        completes(host, 2);
        return host.broker_state_hash();
    };
    const auto pair = [](const char* from, const char* to, double rate) {
        return [=](Host& host) { CHECK(hand_in(host, from, to, {{kStart, rate}}) == 0); };
    };
    const auto none = hash([](Host&) {});
    const auto yen = hash(pair("EUR", "JPY", 160.0));
    CHECK(yen != none);
    CHECK(yen == hash(pair("EUR", "JPY", 160.0)));
    CHECK(yen != hash(pair("EUR", "JPY", 165.0)));
    CHECK(yen != hash(pair("JPY", "EUR", 160.0)));
    CHECK(none == hash([&](Host& host) {
        pair("EUR", "JPY", 160.0)(host);
        CHECK(take_out(host, "EUR", "JPY") == 0);
    }));
}

// A pair can become the account's series, so it counts for no less.
void the_memory_plan_counts_a_pair() {
    declared = "EUR";
    const auto feed_bytes = [](Host& host) {
        pf_memory_plan_input_v1 input{};
        input.struct_size = sizeof input;
        input.version = 1;
        input.chart_bars = 6;
        input.input_tf = input.script_tf = "60";
        pf_memory_plan_v1 plan{};
        plan.struct_size = sizeof plan;
        plan.version = 1;
        CHECK(strategy_memory_plan_v1(host.handle(), &input, &plan) == 0);
        return plan.feed_bytes;
    };
    std::vector<Rate> rates;
    std::vector<std::int64_t> times;
    std::vector<double> values;
    for (int i = 0; i < 1000; ++i) {
        rates.push_back({kStart + i * kHour, 2.0});
        times.push_back(rates.back().from_ms);
        values.push_back(rates.back().value);
    }
    Host none("GBP"), series("GBP"), pair("GBP");
    CHECK(strategy_set_account_currency_fx_series(series.handle(), times.data(), values.data(),
                                                  1000) == 0);
    CHECK(hand_in(pair, "GBP", "EUR", rates) == 0);
    CHECK(feed_bytes(series) > feed_bytes(none));
    CHECK(feed_bytes(pair) >= feed_bytes(series));
}

}  // namespace

// The account's currency, as a compiled script declares it.
extern "C" std::uint32_t strategy_capabilities_api_version() {
    return declared.empty() ? 0 : PF_CAPABILITIES_API_VERSION;
}

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char* error,
                                             std::size_t length) {
    return pineforge::checked_settings::boundary(error, length, [&] {
        pineforge::checked_settings::receipt(
            "{\"declarations\":{\"currency\":\"currency." + declared
                + "\"},\"unresolved\":[],\"version\":1}",
            json, capacity, required);
    });
}

int main() {
    const struct {
        const char* name;
        void (*run)();
    } cases[] = {
        {"a pair answers at its time", a_pair_answers_at_its_time},
        {"each direction is read under its own name", each_direction_is_read_under_its_own_name},
        {"two pairs never make a third", two_pairs_never_make_a_third},
        {"the same pair again replaces its rates", the_same_pair_again_replaces_its_rates},
        {"a refused pair changes nothing", a_refused_pair_changes_nothing},
        {"the chart converts at its pair", the_chart_converts_at_its_pair},
        {"a request of a symbol in a third currency", a_request_of_a_symbol_in_a_third_currency},
        {"a rate in a request is that of the requested bar's opening",
         a_rate_in_a_request_is_that_of_the_requested_bars_opening},
        {"a rate beside a request made during the run is the chart's",
         a_rate_beside_a_request_made_during_the_run_is_the_charts},
        {"a requested bar that opens before the rates has none",
         a_requested_bar_that_opens_before_the_rates_has_none},
        {"a requested bar takes the rate of its own opening",
         a_requested_bar_takes_the_rate_of_its_own_opening},
        {"true range in a registered request", [] { converted_true_range(false, false); }},
        {"true range in a runtime request", [] { converted_true_range(true, false); }},
        {"true range of another symbol, registered", [] { converted_true_range(false, true); }},
        {"true range of another symbol at runtime", [] { converted_true_range(true, true); }},
        {"recalculating a converted bar keeps its predecessor",
         recalculating_a_converted_bar_keeps_its_predecessor},
        {"a requested bar ahead of the first rate is na",
         a_requested_bar_ahead_of_the_first_rate_is_na},
        {"a requested bar without a pair stops the run",
         a_requested_bar_without_a_pair_stops_the_run},
        {"a requested bar in its own currency needs no rate",
         a_requested_bar_in_its_own_currency_needs_no_rate},
        {"the account reads its pair", the_account_reads_its_pair},
        {"a pair stays for the next run", a_pair_stays_for_the_next_run},
        {"the account rate is known ahead of a run", the_account_rate_is_known_ahead_of_a_run},
        {"a live run reads the pairs it began with", a_live_run_reads_the_pairs_it_began_with},
        {"the pairs are part of the state hash", the_pairs_are_part_of_the_state_hash},
        {"the memory plan counts a pair", the_memory_plan_counts_a_pair},
    };
    for (const auto& one : cases) {
        scenario = one.name;
        declared = "USD";
        const int before = failures;
        try {
            one.run();
        } catch (const std::exception& error) {
            ++failures;
            std::fprintf(stderr, "FAIL [%s] unexpected exception: %s\n", scenario, error.what());
        }
        std::printf("%s: %s\n", one.name, failures == before ? "ok" : "FAILED");
    }
    std::printf("test_currency_rates_by_pair: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
