// str.split with an empty separator gives one part for each UTF-16 unit of the
// text, as recorded on TradingView. Text is UTF-8 here, so a letter above
// U+FFFF is two units, and each half is held as its own three-byte sequence.
// The three forms of the split give the same parts.

#include <pineforge/str_utils.hpp>

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

int main() {
    using namespace pineforge;
    using Parts = std::vector<std::string>;

    const detail::o1::Shape shape{};
    std::vector<std::byte> storage(256 * shape.page_bytes);
    detail::FixedMemoryScratchBacking backing({storage.data(), storage.size()}, shape.page_bytes);
    auto store = detail::o1::Store::open(shape, backing);
    ScriptStringScope scope(*store);

    int failures = 0;
    const auto check = [&](const char* name, const std::string& text, const Parts& expected) {
        const auto owned = str_split(text, "");

        const auto range = str_split(ScriptString(text), "");
        Parts stored;
        for (const auto part : range) stored.push_back(part.to_std_string());

        // A window of two bytes is narrower than some of the parts.
        Parts visited(1);
        visit_str_split(text, "", [&](std::string_view slice, bool end) {
            visited.back() += slice;
            if (end) visited.emplace_back();
        }, 2);
        visited.pop_back();

        if (owned == expected && stored == expected && visited == expected
            && range.size() == expected.size()) return;
        std::printf("FAIL: %s: %zu, %zu and %zu parts, expected %zu\n",
                    name, owned.size(), stored.size(), visited.size(), expected.size());
        ++failures;
    };

    check("short text", "abc", {"a", "b", "c"});
    check("empty text", "", {""});
    // U+00E9 (two bytes) and U+4E2D (three) are one unit each. U+1F600 is two:
    // 0x1F600 - 0x10000 = 0xF600, high = 0xD800 + (0xF600 >> 10) = 0xD83D,
    // low = 0xDC00 + (0xF600 & 0x3FF) = 0xDE00.
    check("two-unit letter", "a\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80" "b",
          {"a", "\xC3\xA9", "\xE4\xB8\xAD", "\xED\xA0\xBD", "\xED\xB8\x80", "b"});
    return failures == 0 ? 0 : 1;
}
