#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <type_traits>

using namespace pineforge;

namespace {

struct Bar {
    double src, high, low, close;
    double middle, upper, lower, width;
};

const Bar bars[] = {
    {100, 104, 100, 102, 100, na<double>(), na<double>(), na<double>()},
    {156, 108, 104, 106, 128, 140, 116, 0.1875},
    {128, 114, 110, 112, 128, 142, 114, 0.21875},
};

bool equal(double actual, double expected) {
    return actual == expected || (is_na(actual) && is_na(expected));
}

template <class Channel, class Multiplier>
bool check_missing(const char* function, const char* type, Multiplier mult) {
    const auto label = std::string(function) + " with " + type + " na";
    try {
        Channel missing(3, mult);
        Channel positive(3, Multiplier{2});
        bool ok = true;
        int index = 0;
        for (const auto& bar : bars) {
            const auto actual = missing.compute(bar.src, bar.high, bar.low, bar.close);
            const auto reference = positive.compute(bar.src, bar.high, bar.low, bar.close);
            const auto check = [&](bool condition, const char* expected) {
                if (!condition) {
                    std::cerr << "FAIL: " << label << " on bar " << index << ": "
                              << expected << '\n';
                    ok = false;
                }
            };
            if constexpr (std::is_same_v<Channel, ta::KC>) {
                check(actual.middle == reference.middle, "middle equals the middle with multiplier 2");
                check(is_na(actual.upper) && is_na(actual.lower), "both outer bands are na");
                check(reference.middle == bar.middle && equal(reference.upper, bar.upper)
                          && equal(reference.lower, bar.lower), "bands with multiplier 2");
            } else {
                check(is_na(actual), "width is na");
                check(equal(reference, bar.width), "width with multiplier 2");
            }
            ++index;
        }
        return ok;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << label << ": " << error.what() << '\n';
        return false;
    }
}

template <class Channel, class Multiplier>
bool check_refused(const char* function, Multiplier mult, const char* printed = nullptr) {
    const auto args = std::string("{\"argument\":\"mult\",\"function\":\"") + function
        + "\",\"rule\":\"must_be_positive\"}";
    try {
        (void)Channel(3, mult);
    } catch (const std::exception& error) {
        const auto* info = dynamic_cast<const RunFailureInfo*>(&error);
        if (info && info->run_failure_code() == RunFailureCode::pine_invalid_argument
                && info->run_failure().args && *info->run_failure().args == args
                && (!printed || error.what() == std::string("Error before the first bar: ")
                    + "Invalid value of the 'mult' argument (" + printed + ") in the '"
                    + function + "' function. It must be > 0.")) return true;
        std::cerr << "FAIL: " << function << " with multiplier " << mult
                  << ": wrong error: " << error.what() << '\n';
        return false;
    }
    std::cerr << "FAIL: " << function << " with multiplier " << mult
              << ": expected a nonpositive multiplier error\n";
    return false;
}

template <class Channel>
bool check_channel(const char* function) {
    bool ok = check_missing<Channel>(function, "float", static_cast<float>(na<double>()));
    ok &= check_missing<Channel>(function, "double", na<double>());
    ok &= check_missing<Channel>(function, "int", na<int>());
    ok &= check_missing<Channel>(function, "int64", na<std::int64_t>());
    ok &= check_refused<Channel>(function, 0, "0");
    ok &= check_refused<Channel>(function, -1, "-1");
    // The same numeric values as the integer sentinels are finite as doubles.
    ok &= check_refused<Channel>(function, static_cast<double>(na<int>()));
    ok &= check_refused<Channel>(function, static_cast<double>(na<std::int64_t>()));
    return ok;
}

} // namespace

int main() {
    const bool kc = check_channel<ta::KC>("kc");
    const bool kcw = check_channel<ta::KCW>("kcw");
    return kc && kcw ? 0 : 1;
}
