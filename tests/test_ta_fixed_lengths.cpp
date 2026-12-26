// A fixed length is checked when the call first runs. A percentile can
// receive a different percentage on each call, even on the same bar.
#include "checked_fixed_length_rows.hpp"
#include <pineforge/math.hpp>
#include <pineforge/source/pine_ta_series_stats.hpp>

#include <array>
#include <cmath>
#include <stdexcept>
#include <string>

namespace {

namespace pf = pineforge;
namespace source = pf::source;
namespace ta = pf::ta;
namespace rows = checked_fixed_length;

constexpr const char* nearest = "percentile_nearest_rank";
constexpr const char* linear = "percentile_linear_interpolation";

template <class Call>
void expect_error(Call call, const char* function, const char* argument,
                  const char* rule, const std::string& message) {
    const std::string expected = "Error on bar 2: " + message;
    const std::string args = std::string("{\"argument\":\"") + argument +
        "\",\"function\":\"" + function + "\",\"rule\":\"" + rule + "\"}";
    ta::BarContextScope bar(2, 0);
    try {
        call();
        rows::fail(function, argument, "expected " + expected);
    } catch (const pf::coded<std::runtime_error>& error) {
        if (error.what() != expected)
            rows::fail(function, argument, std::string(error.what()) + "; expected " + expected);
        const auto& failure = error.run_failure();
        if (failure.code != pf::RunFailureCode::pine_invalid_argument ||
            !failure.args || *failure.args != args)
            rows::fail(function, argument, "expected pine_invalid_argument " + args);
    }
}

template <class Fixed, class... Args>
void bad_length(int length, const char* function, Fixed fixed, Args... args) {
    const std::string shown = std::string(function) == "stdev"
        ? "'stdev'->'variance'" : std::string("'") + function + "'";
    const std::string message = "Invalid value of the 'length' argument (" +
        std::to_string(length) + ") in the " + shown + " function. It must be > 0.";
    // Construction has already succeeded outside the error handler.
    for (double close : {10.0, 13.0})
        expect_error([&] { fixed.compute(close, args...); },
                     function, "length", "must_be_positive", message);
}

void invalid_lengths() {
    for (int n : {0, -1}) {
        bad_length(n, "alma", source::PineFixedAlma(n, 0.85, 6));
        bad_length(n, "linreg", source::PineFixedLinreg(n), 0.0);
        bad_length(n, "stdev", source::PineFixedStdev(n));
        bad_length(n, "variance", source::PineFixedVariance(n));
        bad_length(n, "percentrank", source::PineFixedPercentrank(n));
        bad_length(n, nearest, source::PineFixedPercentileNearest(n), 50.0);
        bad_length(n, linear, source::PineFixedPercentileLinear(n), 50.0);
        bad_length(n, "sum", source::PineFixedMathSum(n));
    }
}

using Values = std::array<double, 6>;
constexpr Values closes{10, 13, 12, 17, 20, 18};

template <class Fixed, class Native, class... Args>
Values compare(const char* name, Fixed fixed, Native native, Args... args) {
    Values answers{};
    for (std::size_t i = 0; i < closes.size(); ++i) {
        const double x = closes[i];
        answers[i] = fixed.compute(x, args...);
        if (!rows::same_bits(answers[i], native.compute(x, args...)))
            rows::fail(name, "compute", "different result on bar " + std::to_string(i));
    }
    if (!rows::same_bits(fixed.recompute(19, args...), native.recompute(19, args...)))
        rows::fail(name, "recompute", "different result after replacing the last close");

    pf::OwnedStorage wrapped, plain;
    fixed.observe_owned_storage(wrapped);
    pf::observe_owned_storage(plain, native);
    if (wrapped.usage().complete() != plain.usage().complete() ||
        wrapped.usage().logical_payload_bytes != plain.usage().logical_payload_bytes)
        rows::fail(name, "storage", "the wrapper did not report the underlying window");
    return answers;
}

void check(const char* name, double actual, double expected) {
    if (!rows::same_value(actual, expected) && !(std::fabs(actual - expected) < 1e-12))
        rows::fail(name, "value", rows::number(actual) + "; expected " + rows::number(expected));
}

void valid_lengths() {
    compare("alma", source::PineFixedAlma(3, 0.85, 6), ta::ALMA(3, 0.85, 6));
    compare("alma floor", source::PineFixedAlma(3, 0.6, 4, true), ta::ALMA(3, 0.6, 4, true));
    compare("linreg", source::PineFixedLinreg(3), ta::Linreg(3), 1.0);
    compare("stdev", source::PineFixedStdev(3), ta::StdDev(3));
    compare("sample stdev", source::PineFixedStdev(3, false), ta::StdDev(3, false));
    const auto population = compare("variance", source::PineFixedVariance(3), ta::Variance(3));
    const auto sample = compare("sample variance", source::PineFixedVariance(3, false),
                                ta::Variance(3, false));
    // The first three closes have mean 35/3 and squared deviations totalling 14/3.
    check("variance", population[2], 14.0 / 9);
    check("sample variance", sample[2], 7.0 / 3);

    const auto sums = compare("sum", source::PineFixedMathSum(3), pf::math::Sum(3));
    const auto ranks = compare("percentrank", source::PineFixedPercentrank(3), ta::PercentRank(3));
    const auto medians = compare(nearest, source::PineFixedPercentileNearest(3),
                                 ta::PercentileNearestRank(3), 50.0);
    compare(linear, source::PineFixedPercentileLinear(3),
            ta::PercentileLinearInterpolation(3), 25.0);

    // Sums and middle values include today's close. Rank uses the three
    // preceding closes: on the last bar only 12 and 17 are at most 18.
    const double gap = pf::na<double>();
    const Values totals{gap, gap, 35, 42, 49, 55};
    const Values middle{gap, gap, 12, 13, 17, 18};
    const Values percentages{gap, gap, gap, 100, 100, 200.0 / 3};
    for (std::size_t i = 0; i < closes.size(); ++i) {
        check("sum", sums[i], totals[i]);
        check(nearest, medians[i], middle[i]);
        check("percentrank", ranks[i], percentages[i]);
    }
}

// `lacking` is what a missing percentage gives.
template <class Make, class Call>
void percentages(const char* function, double lacking, Make make, Call call) {
    for (int p : {101, -1}) {
        auto site = make();
        const std::string message = "Invalid value of the 'percentage' argument (" +
            std::to_string(p) + ") in the '" + function +
            "' function. It must be in the range [0..100].";
        const char* rule = p == 101 ? "must_not_exceed_100" : "must_be_positive";
        expect_error([&] { call(site, 99, p, false); }, function, "percentage", rule, message);

        // The failed call did not add 99. Only the next three closes count.
        const double gap = pf::na<double>();
        check(function, call(site, 10, 0, false), gap);
        check(function, call(site, 13, 100, false), gap);
        check(function, call(site, 12, 0, false), 10);
        check(function, call(site, 12, 100, true), 13);
        expect_error([&] { call(site, 99, p, true); }, function, "percentage", rule, message);

        // A missing percentage still adds the close. The last three closes
        // after the next call are 12, 17 and 15.
        // expectation corrected: na -> 12 for the nearest rank, because
        // TradingView gives the smallest value (recorded 15 December 2026).
        check(function, call(site, 17, gap, false), lacking);
        check(function, call(site, 15, 100, false), 17);
        check(function, call(site, 15, gap, true), lacking);
    }
}

// A call whose length is wrong as well names its percentage.
void percentage_before_length() {
    const auto refuses = [](const char* function, auto call) {
        expect_error(call, function, "percentage", "must_not_exceed_100",
                     std::string("Invalid value of the 'percentage' argument (101) in the '") +
                         function + "' function. It must be in the range [0..100].");
    };
    refuses(nearest, [] { source::PineFixedPercentileNearest(0).compute(99, 101); });
    refuses(linear, [] { source::PineFixedPercentileLinear(0).compute(99, 101); });
    refuses(nearest, [] { source::SeriesPercentileNearestRank{}.compute(99, 0, 101); });
    refuses(linear, [] { source::SeriesPercentileLinear{}.compute(99, 101, 0); });
}

void percentile_arguments() {
    const auto fixed = [](auto& site, double x, double p, bool again) {
        return again ? site.recompute(x, p) : site.compute(x, p);
    };
    const double gap = pf::na<double>();
    percentages(nearest, 12, [] { return source::PineFixedPercentileNearest(3); }, fixed);
    percentages(linear, gap, [] { return source::PineFixedPercentileLinear(3); }, fixed);
    percentages(nearest, 12, [] { return source::SeriesPercentileNearestRank{}; },
                [](auto& site, double x, double p, bool again) {
                    return again ? site.recompute(x, 3, p) : site.compute(x, 3, p);
                });
    percentages(linear, gap, [] { return source::SeriesPercentileLinear{}; },
                [](auto& site, double x, double p, bool again) {
                    return again ? site.recompute(x, p, 3) : site.compute(x, p, 3);
                });
}

}  // namespace

int main() {
    invalid_lengths();
    valid_lengths();
    percentile_arguments();
    percentage_before_length();
    return rows::failures() ? 1 : 0;
}
