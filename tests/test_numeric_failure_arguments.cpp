#include <pineforge/run_failure.hpp>
#include <pineforge/ta.hpp>

#include <iostream>
#include <stdexcept>
#include <string_view>

int main() {
    // Exercise an actual raising site. Both the implementation with the
    // spelling and the one with its code must compile against this test.
    try {
        (void)pineforge::ta::pivot_levels_type("");
    } catch (const std::invalid_argument& error) {
        const auto failure = pineforge::classify_run_failure(error);
        constexpr std::string_view expected =
            R"({"argument":1006,"function":1280,"rule":"unknown_option"})";
        if (static_cast<unsigned>(failure.code) == 15 && failure.args &&
            *failure.args == expected) return 0;
        std::cerr << "Expected failure 15 with " << expected << ", got "
                  << static_cast<unsigned>(failure.code) << " with "
                  << (failure.args ? *failure.args : "{}") << '\n';
        return 1;
    }
    std::cerr << "Missing invalid method failure\n";
    return 1;
}
