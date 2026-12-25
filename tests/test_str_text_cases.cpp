#include "str_format_failure.hpp"

#include <pineforge/str_utils.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace pineforge;

template <class Call>
bool refused(Call call, const char* message) {
    const std::string expected = std::string("Error on bar 7: ") + message;
    const auto got = format_failure(call);
    if (got == expected) return true;
    std::cerr << "Expected " << expected << ", got "
              << (got.empty() ? "no refusal" : got) << '\n';
    return false;
}

bool check(std::string_view rule) {
    ta::BarContextScope bar(7, 0);
    if (rule == std::string_view{"braces"}) {
        // Recorded on TradingView (text reading).
        return refused([] { str_format_values("A{0", {7}); },
                       "Unmatched braces in the pattern.");
    }
    if (rule == std::string_view{"index"}) {
        // Recorded on TradingView (text reading).
        return refused([] { str_format_values("A{x}B{0}", {7}); },
                       "can't parse argument number: x")
            // Nothing between the braces is no number either.
            && refused([] { str_format_values("A{}B{0}", {7}); },
                       "can't parse argument number: ");
    }
    if (rule == std::string_view{"number"}) {
        // Recorded on TradingView (text reading).
        return refused([] { str_format_values("A{0,number,0.00}B", {"007"}); },
                       "Cannot format given Object as a Number");
    }
    if (rule == std::string_view{"quote"}) {
        // Recorded on TradingView (text reading).
        return refused([] { str_format_time(980985600000LL, "yyyy'MM", "UTC"); },
                       "Invalid `format` value for the str.format_time() function: `yyyy'MM`.");
    }
    if (rule == std::string_view{"bytes"}) {
        const auto pattern = std::string("yyyy\0MM", 7);
        if (str_format_time(980985600000LL, pattern, "UTC") != "2001") return false;
        constexpr long long timestamp = 42LL * 86'400'000;
        // tx2b3: a trailing tab remains literal after the calendar fields.
        return str_format_time(timestamp, "yyyy-MM-dd\t", "UTC") == "1970-02-12\t";
    }
    if (rule == std::string_view{"match"}) {
        // Equivalent group spellings must select the same part of the match.
        return str_match("!ABCD!", "A(BC)D") == str_match("!ABCD!", "A([B]C)D")
            && str_match("AB", "(X)?AB") == str_match("AB", "([X])?AB");
    }
    if (rule == std::string_view{"ordinary"}) {
        return str_tostring(1.2345678901, "mintick", 0) == "1.2345678901"
            && str_tostring(1.75, "mintick", -1) == "1.75";
    }

    const detail::o1::Shape shape{};
    std::vector<std::byte> storage(256 * shape.page_bytes);
    detail::FixedMemoryScratchBacking backing({storage.data(), storage.size()}, shape.page_bytes);
    auto store = detail::o1::Store::open(shape, backing);
    ScriptStringScope scope(*store);
    if (rule == std::string_view{"zeros"}) {
        // Recorded on TradingView (text reading).
        if (str_format_values("A{0000000000}B{0}", {7}) != "A7B7") return false;
        // Recorded on TradingView (text reading).
        if (str_format_values("A{1}B{0}", {7}) != "A{1}B7") return false;
        // Recorded on TradingView (text reading).
        if (str_format_values(ScriptString("{00000000001}:{00000000000}"), {7, 8}) != "8:7")
            return false;
        // expectation corrected: matching literals -> matching errors, because the index overflows.
        const char* message = "can't parse argument number: 18446744073709551616";
        const std::string pattern = "{18446744073709551616}:{0}";
        return refused([&] { str_format_values(pattern, {7}); }, message)
            && refused([&] { str_format(pattern, {"7"}); }, message)
            && refused([&] { str_format_values(ScriptString(pattern), {7}); }, message);
    }
    if (rule == std::string_view{"stored"}) {
        return str_tostring(*store, 1.2345678901, "mintick", 0) == "1.2345678901"
            && str_tostring(*store, 1.75, "mintick", -1) == "1.75";
    }
    if (rule == std::string_view{"split"}) {
        // A byte regex can cut a UTF-8 sequence. The cut bytes are one part,
        // and the text on both sides of them keeps its own parts.
        const auto truncated = str_match(u8"中", "..");
        if (truncated.size() != 2) return false;
        const auto whole = str_split(ScriptString(truncated), "");
        if (str_split(truncated, "") != std::vector<std::string>{truncated}
            || whole.size() != 1 || whole[0] != truncated) return false;
        // expectation corrected: one part -> three parts, because an empty
        // separator gives one part for each UTF-16 unit, as recorded on TradingView.
        const auto mixed = "a" + truncated + "b";
        const auto parts = str_split(ScriptString(mixed), "");
        if (str_split(mixed, "") != std::vector<std::string>{"a", truncated, "b"}
            || parts.size() != 3 || parts[0] != "a" || parts[1] != truncated
            || parts[2] != "b") return false;
        const auto empty = str_split(ScriptString(""), "");
        // Recorded on TradingView (text reading).
        return str_split("", "").size() == 1 && empty.size() == 1;
    }
    return false;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (check(argv[1])) return 0;
    std::cerr << "FAIL: " << argv[1] << '\n';
    return 1;
}
