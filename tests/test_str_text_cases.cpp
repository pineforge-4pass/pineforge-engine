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
                       "can't parse argument number: x");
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
        constexpr long long timestamp = 981173100000LL; // 2001-02-03 04:05 UTC
        // Recorded on TradingView (text reading).
        return str_format_time(timestamp, "yyyy-MM-dd\t", "UTC") == "2001-02-03\t";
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
        const std::string pattern = "{18446744073709551616}:{0}";
        return str_format_values(pattern, {7}) == str_format(pattern, {"7"});
    }
    if (rule == std::string_view{"stored"}) {
        return str_tostring(*store, 1.2345678901, "mintick", 0) == "1.2345678901"
            && str_tostring(*store, 1.75, "mintick", -1) == "1.75";
    }
    if (rule == std::string_view{"split"}) {
        // A byte regex can cut a UTF-8 sequence. Preserve the complete
        // source, including valid text on both sides of the cut.
        const auto truncated = str_match(u8"中", "..");
        if (truncated.size() != 2) return false;
        for (const auto& bytes : {truncated, "a" + truncated + "b"}) {
            const auto parts = str_split(ScriptString(bytes), "");
            if (str_split(bytes, "") != std::vector<std::string>{bytes}
                || parts.size() != 1 || parts[0] != bytes) return false;
        }
        // Recorded on TradingView (text reading).
        if (str_split("abc", "") != std::vector<std::string>{"a", "b", "c"}) return false;
        // The two unpaired UTF-16 units use their lossless WTF-8 spelling.
        const std::vector<std::string> units{"a", u8"é", u8"中", "\xed\xa0\xbd", "\xed\xb9\x82"};
        const auto parts = str_split(ScriptString(u8"aé中🙂"), "");
        // Recorded on TradingView (text reading).
        if (str_split(u8"aé中🙂", "") != units || parts.size() != units.size()) return false;
        // Recorded on TradingView (text reading).
        for (std::size_t i = 0; i < units.size(); ++i)
            if (parts[i] != units[i]) return false;
        const auto empty = str_split(ScriptString(""), "");
        // Recorded on TradingView (text reading).
        return str_split("", "") == std::vector<std::string>{""}
            && empty.size() == 1 && empty[0].empty();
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
