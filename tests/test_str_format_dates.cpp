#include <pineforge/run_failure.hpp>
#include <pineforge/str_utils.hpp>

#include <cstddef>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace pineforge;

int main() {
    // Tuesday, 14 November 2023 at 22:13:20 UTC.
    constexpr long long stamp = 1700000000000LL;
    const struct {
        const char* pattern;
        StrFormatValue value;
        const char* expected;
    } cases[] = {
        {"{0,date}", stamp, "Nov 14, 2023"},
        {"{0,date,medium}", stamp, "Nov 14, 2023"},
        {"{0,date,short}", stamp, "11/14/23"},
        {"{0,date,long}", stamp, "November 14, 2023"},
        {"{0,date,full}", stamp, "Tuesday, November 14, 2023"},
        {"{0,time}", stamp, "10:13:20\u202FPM"},
        {"{0,time,medium}", stamp, "10:13:20\u202FPM"},
        {"{0,time,short}", stamp, "10:13\u202FPM"},
        {"{0,time,long}", stamp, "10:13:20\u202FPM UTC"},
        {"{0,time,full}", stamp, "10:13:20\u202FPM Coordinated Universal Time"},
        {"{0,date,yyyy-MM-dd HH:mm}", stamp, "2023-11-14 22:13"},
        {"{0,time,HH:mm:ss.SSS}", -1.5, "23:59:59.999"},
        // A missing number means midnight at the epoch only for a date or time.
        {"{0,date} {0,time} {0,date,yyyy-MM-dd} {0}", na<int>(),
         "Jan 1, 1970 12:00:00\u202FAM 1970-01-01 NaN"},
        {"{0,date,short}", 9.2e18, "9,200,000,000,000,000,000"},
        {"{0,time}", -std::numeric_limits<double>::infinity(), "-∞"},
        // Names ignore case and surrounding blanks. Patterns keep their own text.
        {"{+0, DATE\t, Short }", stamp, "11/14/23"},
        {"{0, NuMbEr, InTeGer }", 1234.5, "1,234"},
        {"{0,,#} {0,}", 1234.5, "1,234.5 1,234.5"},
        {"{0,date, yyyy{}} {0,time,HH'},'mm}", stamp, " 2023{} 22},13"},
        {"a {0,date,{", stamp, "a "},
        {"a} {009,date,short} {0}}", 7, "a} {9} 7}"},
        {"{+0,Choice,{1,number}}", 7, "{+0,Choice,{1,number}}"},
        {"{0,choice,unused}", "word", "word"},
    };
    int failures = 0;
    for (const auto& row : cases) {
        try {
            const auto got = str_format_values(row.pattern, {row.value});
            if (got == row.expected) continue;
            std::cerr << row.pattern << ": expected " << row.expected << ", got " << got << '\n';
        } catch (const std::exception& e) {
            std::cerr << row.pattern << ": " << e.what() << '\n';
        }
        ++failures;
    }

    const struct {
        const char* pattern;
        const char* rule;
        const char* message;
    } errors[] = {
        {"{0,date}", "unsupported_combination", "Cannot format given Object as a Date"},
        {"{0,time}{0,number}", "unsupported_combination", "Cannot format given Object as a Date"},
        {"{1,  MiXeD}", "unparseable", "unknown format type: MiXeD"},
        // A later pattern error wins over an earlier argument error, even for a missing slot.
        {"prefix {0,number} {9,Other}", "unparseable", "unknown format type: Other"},
        {"{-2}", "unparseable", "negative argument number: -2"},
        {"{10000}", "unparseable", "10000 exceeds the ArgumentIndex implementation limit"},
        {"{2147483648}", "unparseable", "can't parse argument number: 2147483648"},
    };
    for (const auto& row : errors) {
        std::string emitted;
        try {
            visit_str_format_values(row.pattern, {"text", stamp},
                                    [&](std::string_view part) { emitted += part; });
            std::cerr << row.pattern << ": expected an error, got " << emitted << '\n';
        } catch (const std::exception& e) {
            const auto failure = classify_run_failure(e);
            const std::string args = std::string(R"({"function":"str.format","rule":")") + row.rule + "\"}";
            if (emitted.empty() && failure.code == RunFailureCode::pine_invalid_argument
                && failure.args && *failure.args == args
                && e.what() == std::string("Error before the first bar: ") + row.message) continue;
            std::cerr << row.pattern << ": got " << e.what() << " after " << emitted << '\n';
        }
        ++failures;
    }

    const detail::o1::Shape shape{};
    std::vector<std::byte> storage(256 * shape.page_bytes);
    detail::FixedMemoryScratchBacking backing({storage.data(), storage.size()}, shape.page_bytes);
    auto store = detail::o1::Store::open(shape, backing);
    ScriptStringScope scope(*store);
    const ScriptString pattern("{0,number,#.##} on {1,date,yyyy-MM-dd} at {1,time,long}");
    try {
        if (str_format_values(pattern, {1.25, stamp}) != "1.25 on 2023-11-14 at 10:13:20\u202FPM UTC") {
            std::cerr << "Wrong date or time in stored text\n";
            ++failures;
        }
    } catch (const std::exception& e) {
        std::cerr << "Stored text: " << e.what() << '\n';
        ++failures;
    }
    return failures ? 1 : 0;
}
