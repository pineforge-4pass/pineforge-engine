// SPDX-License-Identifier: Apache-2.0
// A strategy that the converter of 1.16.0 wrote puts the run's largest drop and rise, by the
// names max_drawdown_ and max_runup_, bare into any expression, and nobody converts it anew.
// It has to compile with these headers and to mean the same. Every statement of on_source_bar
// that names one of the two has the form in which that converter writes it. Each result is
// compared with the same expression on a plain number, and the two numbers are reckoned by
// hand for every bar.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/source/pine_ta_length.hpp>
#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;
#define CHECK(value) do { if (!(value)) { ++failures; \
    std::printf("FAIL line %d, bar %d: %s\n", __LINE__, at, #value); } } while (0)

// One unit is bought at 100 on the second bar and kept. The equity starts at 10000. A loss
// is a drop from there, and a gain is a rise from there.
constexpr double kPrices[] = {100, 100, 90, 120, 120, 85, 130, 125};
constexpr double kDrop[] = {0, 0, 10, 10, 10, 15, 15, 15};
constexpr double kRise[] = {0, 0, 0, 20, 20, 20, 30, 30};

bool same(double a, double b) { return a == b || (is_na(a) && is_na(b)); }

// Every converted file brings these along. Their signatures are what counts here.
struct _PFTvFormatValue {
    enum class Kind { Number, Text } kind;
    double number = 0.0;
    std::string text;

    template <class T, std::enable_if_t<std::is_arithmetic_v<T> &&
                                        !std::is_same_v<T, bool>, int> = 0>
    _PFTvFormatValue(T value)
        : kind(Kind::Number),
          number(is_na(value) ? na<double>() : static_cast<double>(value)) {}
    _PFTvFormatValue(bool value)
        : kind(Kind::Text), text(value ? "true" : "false") {}
    _PFTvFormatValue(const std::string& value)
        : kind(Kind::Text), text(value) {}
    _PFTvFormatValue(const char* value)
        : kind(Kind::Text), text(value) {}
};

std::string pine_str_tostring_tv(double value, const std::string& format_mode = "",
                                 double mintick = 0.0) {
    return pine_str_tostring(value, format_mode, mintick);
}
template <class T, std::enable_if_t<std::is_integral_v<T> &&
                                    !std::is_same_v<T, bool>, int> = 0>
std::string pine_str_tostring_tv(T value, const std::string& format_mode = "",
                                 double mintick = 0.0) {
    return pine_str_tostring_tv(
        is_na(value) ? na<double>() : static_cast<double>(value),
        format_mode, mintick);
}

class GeneratedStrategy : public pineforge::source::PineStrategyHost {
public:
    pineforge::source::PineFixedSma _ta_sma_1, plain_sma;
    ta::Change _ta_change_2, plain_change;
    double worst = 0;
    double first = na<double>();
    bool _pf_var_init_first = false;
    std::vector<double> numbers;
    Series<double> _strat_max_drawdown;

    GeneratedStrategy() : _ta_sma_1(3), plain_sma(3) {
        pineforge::source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 2;
        this->configure_pine_strategy(cfg);
    }

    double twice(double x) { return (x * 2); }

    void on_source_bar(const Bar&) override {
        const int at = pine_bar_index();
        const double a = kDrop[at], b = kRise[at];

        // A plain name, a sum, a call, the largest and the smallest of some values.
        double drop = 0.0, rise = 0.0;
        drop = max_drawdown_;
        rise = max_runup_;
        CHECK(drop == a && rise == b);
        const double both = (max_drawdown_ + (max_runup_ * 2));
        CHECK(both == a + b * 2);
        const double doubled = twice(max_drawdown_);
        CHECK(doubled == a * 2);
        const double three = ([&]() -> double { double _v0 = (double)(max_drawdown_);
            double _v1 = (double)(max_runup_); double _v2 = (double)(5);
            if (is_na(_v0) || is_na(_v1) || is_na(_v2)) return na<double>(); double _out = _v0;
            _out = std::max(_out, _v1); _out = std::max(_out, _v2); return _out; }());
        CHECK(three == std::max({a, b, 5.0}));
        const double size = std::abs(max_drawdown_);
        CHECK(size == a);
        const double rounded = [&](){
            auto _pf_w = ((std::round(max_runup_ * std::pow(10.0, 2)) / std::pow(10.0, 2)));
            if constexpr (std::is_floating_point_v<decltype(_pf_w)>
                          || std::is_same_v<decltype(_pf_w), bool>) return (double)_pf_w;
            else return is_na(_pf_w) ? na<double>() : (double)_pf_w; }();
        CHECK(rounded == b);

        // na and nz, a choice with a number, with na and between the two.
        const bool missing = is_na(max_drawdown_);
        CHECK(!missing);
        const double filled = ([&]{ auto _nz_v = (max_drawdown_);
            return is_na(_nz_v) ? (0.0) : _nz_v; }());
        CHECK(filled == a);
        const double filled_with = ([&]{ auto _nz_v = (max_runup_);
            return is_na(_nz_v) ? ((-1)) : _nz_v; }());
        CHECK(filled_with == b);
        const double chosen = ((at > 5) ? (max_drawdown_) : (0));
        CHECK(chosen == (at > 5 ? a : 0));
        const double chosen_na = ((at > 5) ? (max_runup_) : (na<double>()));
        CHECK(same(chosen_na, at > 5 ? b : na<double>()));
        const double either = ((at > 5) ? (max_drawdown_) : (max_runup_));
        CHECK(either == (at > 5 ? a : b));

        // The value of the bar before, a running value, a mean and a change.
        _strat_max_drawdown.push(max_drawdown_);
        const double before = _strat_max_drawdown[1];
        CHECK(same(before, at ? kDrop[at - 1] : na<double>()));
        worst = ([&]() -> double { double _v0 = (double)(worst); double _v1 = (double)(max_drawdown_);
            if (is_na(_v0) || is_na(_v1)) return na<double>(); double _out = _v0;
            _out = std::max(_out, _v1); return _out; }());
        CHECK(worst == a);
        if (!_pf_var_init_first) {
            first = max_runup_;
            _pf_var_init_first = true;
        }
        CHECK(first == 0);
        const double mean = (history_advances_new_bar() ? _ta_sma_1.compute(max_drawdown_)
                                                        : _ta_sma_1.recompute(max_drawdown_));
        CHECK(same(mean, plain_sma.compute(a)));
        const double moved = (history_advances_new_bar() ? _ta_change_2.compute(max_runup_)
                                                         : _ta_change_2.recompute(max_runup_));
        CHECK(same(moved, plain_change.compute(b)));

        // Text and lists.
        const std::string words = (((std::string("drop ")
            + pine_str_tostring_tv(max_drawdown_, std::string(), syminfo_mintick_))
            + std::string(", rise ")) + pine_str_tostring_tv(max_runup_, std::string("#.##"), syminfo_mintick_));
        CHECK(words == "drop " + pine_str_tostring(a, "", syminfo_mintick_) + ", rise "
                           + pine_str_tostring(b, "#.##", syminfo_mintick_));
        const std::vector<_PFTvFormatValue> parts =
            {_PFTvFormatValue(max_drawdown_), _PFTvFormatValue(max_runup_)};
        CHECK(parts[0].kind == _PFTvFormatValue::Kind::Number && parts[0].number == a);
        CHECK(parts[1].kind == _PFTvFormatValue::Kind::Number && parts[1].number == b);
        numbers.push_back(max_drawdown_);
        CHECK(numbers.back() == a);
        const auto pair = std::vector<double>{max_drawdown_, max_runup_};
        CHECK((pair == std::vector<double>{a, b}));

        // A comparison, and a size that hangs on one.
        const bool deeper = (([&]{ auto _pna_l = (max_drawdown_); auto _pna_r = (max_runup_);
            double _pfc_l = static_cast<double>(_pna_l); double _pfc_r = static_cast<double>(_pna_r);
            bool _pfc_eq = (_pfc_l == _pfc_r) || (std::isfinite(_pfc_l) && std::isfinite(_pfc_r)
                && std::fabs(_pfc_l - _pfc_r) <= 1e-10);
            return !is_na(_pna_l) && !is_na(_pna_r) && ((_pfc_l > _pfc_r) && !_pfc_eq); }()));
        CHECK(deeper == (a > b));
        if (at == 0) {
            strategy_entry(std::string("L"), true, na<double>(), na<double>(),
                (([&]{ auto _pna_l = (max_drawdown_); auto _pna_r = (50);
                    double _pfc_l = static_cast<double>(_pna_l); double _pfc_r = static_cast<double>(_pna_r);
                    return !is_na(_pna_l) && !is_na(_pna_r) && (_pfc_l > _pfc_r); }()) ? (2) : (1)),
                "", "", 0, -1);
        }
    }
};

} // namespace

int main() {
    std::vector<Bar> bars;
    for (const double price : kPrices)
        bars.push_back({price, price, price, price, 1,
                        1704067200000LL + static_cast<std::int64_t>(bars.size()) * 60000});
    GeneratedStrategy strategy;
    strategy.run(bars.data(), static_cast<int>(bars.size()));
    const int at = static_cast<int>(strategy.numbers.size());
    CHECK(strategy.last_error().empty() && strategy.numbers.size() == bars.size());
    CHECK(strategy.live_position_size() == 1);
    std::printf("%d bars, %d failures\n", at, failures);
    return failures ? 1 : 0;
}
