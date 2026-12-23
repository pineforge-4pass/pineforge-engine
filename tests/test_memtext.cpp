#include <pineforge/checked_settings.hpp>
#include <pineforge/array.hpp>
#include <pineforge/str_utils.hpp>
#include <pineforge/detail/scratch_directory.hpp>
#include <pineforge/detail/disk_id_table.hpp>
#include <pineforge/trade_text_source.hpp>
#include <pineforge/selected_window_plan.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/report_sink_writer.hpp"
#include "../src/source/multi_day_periods.hpp"
#include "../src/trade_text_writer.hpp"
#include "../src/timezone.hpp"
#include "plain_store_row.hpp"

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {
// Count even short-lived scratch, excluding fixture construction and the
// caller's preallocated output. Total requested is an upper bound on peak.
thread_local std::size_t* allocated = nullptr;
template<class Work>
std::size_t measure(Work work) {
    struct Reset { ~Reset() { allocated = nullptr; } } reset;
    std::size_t bytes = 0;
    allocated = &bytes;
    work();
    return bytes;
}
}

void* operator new(std::size_t n) {
    if (allocated) *allocated += n;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try { return ::operator new(n); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t n, const std::nothrow_t& tag) noexcept { return ::operator new(n, tag); }
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }

namespace pineforge::source {
struct RequestTextTestAccess {
    static void caller_text() {
        PineStrategyHost::RequestCallerIds ids;
        const std::string suffix = std::string(8000, 'a') + '\0' + 'z';
        for (std::int64_t site = 0; site < 10000; ++site) {
            PineStrategyHost::RequestCallerKey key;
            key.first = site;
            auto borrowed = site == 5000 ? suffix : std::string{};
            key.text = borrowed;
            ids.emplace(key, site + 1);
        }
        assert(ids.resident_runs() <= CacheDefaults::NativeWindows{}.caller_window_runs);
        std::size_t visited = 0;
        ids.for_each([&](const auto& key, auto, auto caller) {
            // A suffix outlives the insertion buffer and keeps its original position.
            assert(key.text == (visited == 5000 ? std::string_view(suffix) : std::string_view{}));
            assert(caller == ++visited);
        });
        assert(visited == 10000);
    }
};
}

namespace {
namespace cs = pineforge::checked_settings;

void decimal_scratch() {
    const std::string zeros(80000, '0');
    const auto input = "-" + zeros + "9223372036854775808." + zeros + "e+" + zeros + "0";
    const auto reference = cs::integer("-9223372036854775808", 64);
    std::int64_t result = 0;
    const auto bytes = measure([&] { result = cs::integer(input, 64); });
    // The sign and 19 significant digits fit on the stack.
    assert(bytes == 0 && result == reference);
}

void borrowed_choices() {
    cs::Setting owned{"mode", "enum", "0"};
    for (int n = 0; n < 12000; ++n) {
        owned.options.push_back(std::string(100, 'x') + std::to_string(n));
        owned.option_values.push_back(std::to_string(n * 2));
    }
    const auto& label = owned.options.back();
    const auto reference = cs::validate(owned, label);
    cs::Setting spec{"mode", "enum", "0"};
    const auto bytes = measure([&] {
        const cs::SettingChoices choices{owned.options, owned.option_values};
        // The last borrowed label maps to its explicit value.
        assert(cs::validate(spec, label, choices) == reference);
        // Numeric lookup searches the same value table.
        assert(cs::validate(spec, reference, choices) == reference);
    });
    assert(bytes == 0);
}

void setting_receipt() {
    cs::Setting spec{"mode", "enum", "0"};
    spec.options = {"a\"\\", std::string(20000, '\x01')};
    spec.option_values = {"0", "7"};
    const auto reference = cs::describe(spec, "7");
    const cs::SettingChoices choices{spec.options, spec.option_values};
    std::string output(reference.size() + 1, '?');
    std::size_t required = 0;
    constexpr std::size_t window = 3;
    std::size_t high = 0;
    std::string stream;
    cs::visit_description(spec, "7", choices, [&](std::string_view part) {
        high = std::max(high, part.size());
        stream += part;
    }, window);
    // Even a six-byte escape can cross the output window.
    assert(high <= window && stream == reference && stream.find("\\u0001") != stream.npos);
    const auto bytes = measure([&] {
        cs::describe_receipt(spec, "7", choices, output.data(), output.size(), &required, window);
    });
    // Both passes use caller storage, including the final NUL.
    assert(bytes == 0 && required == output.size() && output == reference + '\0');
    const int status = cs::boundary(nullptr, 0, [&] {
        cs::describe_receipt(spec, "7", choices, output.data(), output.size() - 1, &required, window);
    });
    // A short buffer must not hold partial JSON.
    assert(status == PF_SETTINGS_BUFFER_TOO_SMALL && output[0] == '\0' && required == output.size());
}

void number_and_format_windows() {
    pineforge::ScriptCacheScope scope(pineforge::ScriptCachePolicy{});
    const std::string digits(90000, '0');
    const auto pattern = "  #." + digits + "%  ";
    const std::string fmt = "{1}{0,number," + pattern + "}{1}";
    const std::vector<pineforge::StrFormatValue> args{0.25, digits};
    const auto reference = digits + pineforge::str_tostring(0.25, pattern) + digits;
    std::string output;
    output.reserve(reference.size());
    constexpr std::size_t window = 13;
    std::size_t high = 0;
    auto bytes = measure([&] {
        pineforge::visit_str_format_values(fmt, args, [&](std::string_view part) {
            high = std::max(high, part.size());
            output += part;
        }, window);
    });
    // Deferred zeros and repeated arguments need no working copy.
    assert(high <= window && bytes == 0 && output == reference);
    assert(output == pineforge::str_format_values(fmt, args));
}

void calendar_format_window() {
    std::string pattern, reference;
    for (int i = 0; i < 10000; ++i) {
        pattern += "yyyy:MMmm Z %s 'Z' ";
        // expectation corrected: "1970:%Mm +0000 0 Z " -> two fields for MMmm and
        // the second for s, because each run of a letter is a field and a percent
        // is an ordinary sign, as recorded on TradingView, 23 December 2026.
        reference += "1970:0100 +0000 %0 Z ";
    }
    // A quoted text longer than both transfer and render windows.
    const std::string quoted(80000, 'a');
    pattern += "'" + quoted + "'";
    reference += quoted;
    std::string output;
    output.reserve(reference.size());
    std::size_t high = 0;
    constexpr std::size_t window = 17;
    const auto bytes = measure([&] {
        pineforge::visit_str_format_time(0, pattern, "UTC", [&](std::string_view part) {
            high = std::max(high, part.size());
            output += part;
        }, window);
    });
    assert(bytes <= pineforge::CacheDefaults::TextWindows::time_work_bytes && high <= window);
    assert(output == reference && output == pineforge::str_format_time(0, pattern, "UTC"));
}

void split_window() {
    std::string input(120000, ',');
    input += std::string(90000, 'a') + ",";
    const auto reference = pineforge::str_split(input, ",");
    std::size_t field = 0, offset = 0, high = 0;
    constexpr std::size_t window = 23;
    const auto bytes = measure([&] {
        pineforge::visit_str_split(input, ",", [&](std::string_view part, bool end) {
            high = std::max(high, part.size());
            // Each field ends once, including empty fields.
            assert(reference.at(field).compare(offset, part.size(), part) == 0);
            offset += part.size();
            if (end) {
                assert(offset == reference.at(field++).size());
                offset = 0;
            }
        }, window);
    });
    assert(bytes <= window * 4 && high <= window && field == reference.size());
}

void scratch_text() {
    namespace detail = pineforge::detail;
    const std::string directory(100000, 'd');
    int error = 0;
    bool memory = false;
    const auto probe = [](const char*, std::uint64_t& type) { type = 0x01021994; return 0; };
    std::string reference;
    detail::resolve_scratch_directory(directory, reference, error, memory, probe);
    std::string note;
    note.reserve(reference.size());
    constexpr std::size_t window = 11;
    std::size_t high = 0;
    auto bytes = measure([&] {
        detail::visit_scratch_directory(directory, error, memory, probe, [&](std::string_view part) {
            high = std::max(high, part.size());
            note += part;
        }, window);
    });
    // Preserve the complete rejected path.
    assert(bytes == 0 && high <= window && note == reference && note.find(directory) != note.npos);
    detail::ScratchPath path;
    assert(!path.build(directory, "/", "prefix", "-XXXXXX") && errno == ENAMETOOLONG);
    assert(path.build("/tmp", "/", "prefix", "-XXXXXX") && std::string_view(path.data()) == "/tmp/prefix-XXXXXX");
    // The runtime fallback preserves an existing trailing slash.
    assert(path.build("/tmp/", "/", ".pineforge-runtime", "-XXXXXX")
           && std::string_view(path.data()) == "/tmp//.pineforge-runtime-XXXXXX");
}

void calendar_inputs() {
    pineforge::SelectedPlanRequest request{};
    request.end_ms = 60000;
    request.input_tf = request.script_tf = "1";
    request.engine_timezone = request.chart_timezone = "bad zone";
    request.session = "24x7";
    const auto reference = pineforge::plan_selected_primary(nullptr, 0, request);
    request.engine_timezone = request.chart_timezone = std::string(90000, ' ');
    request.session.assign(90000, 'x');
    const auto bytes = measure([&] {
        const auto result = pineforge::plan_selected_primary(nullptr, 0, request);
        // Zone failure precedes session parsing, regardless of input lengths.
        assert(result.status == reference.status && result.option == "engine_timezone");
    });
    assert(bytes <= pineforge::CacheDefaults::calendar_text_bytes);
}

void offset_slices() {
    using pineforge::tz_util::normalize_timezone_for_posix;
    const auto reference = normalize_timezone_for_posix("UTC+5:30");
    const auto padded = "UTC+" + std::string(80000, '0') + "5:" + std::string(80000, '0') + "30";
    const auto bytes = measure([&] {
        assert(normalize_timezone_for_posix(padded) == reference);
    });
    assert(bytes <= pineforge::CacheDefaults::calendar_text_bytes);
}

struct TextHost : pineforge::source::PineStrategyHost {
    void on_source_bar(const pineforge::Bar&) override {}
    using PineStrategyHost::presented_closed_trade;
    using PineStrategyHost::visit_presented_closed_text;
    using PineStrategyHost::prepare_sink_trade;
    using BacktestEngine::visit_open_trade_entry;
    using BacktestEngine::trades_;
    using BacktestEngine::get_input_string;
    using BacktestEngine::visit_input_string;
    void open(const std::string& text) {
        position_side_ = pineforge::PositionSide::LONG;
        pyramid_entries_.emplace_back();
        pyramid_entries_.back().entry_id = text;
        pyramid_entries_.back().entry_comment = text;
    }
};

void sink_configuration() {
    namespace sink = pineforge::report_sink;
    using Policy = pineforge::CacheDefaults::TextWindows;
    const std::string long_name(4 * Policy::run_name_bytes, 'x');
    const std::string long_path(32 * Policy::path_bytes, 'd');
    const pf_report_sink_v1 descriptor{sizeof(pf_report_sink_v1), 1,
                                       long_path.c_str(), long_name.c_str(), "."};
    TextHost host;
    const auto stored = measure([&] {
        // Admission succeeds; header validation is deferred.
        assert(host.set_report_sink_v1(&descriptor) == 0);
    });
    assert(stored <= Policy::run_name_bytes + Policy::sink_path_bytes + Policy::path_bytes);
    auto attempt = [&](const char* name, const char* directory) {
        auto config = descriptor;
        config.run_id = name;
        config.scratch_dir = directory;
        std::string error;
        const auto bytes = measure([&] {
            sink::LineWriter writer(config);
            try { writer.write_header({}); }
            catch (const sink::WriterError& e) { error = e.what(); }
        });
        // The writer needs only its line, transport and path.
        assert(bytes <= Policy::run_name_bytes + 128 * 1024);
        return error;
    };
    const std::string boundary(Policy::run_name_bytes, 'x');
    const auto expected = attempt(boundary.c_str(), ".");
    // The same wire refusal precedes open for both oversized names.
    assert(!expected.empty() && attempt(long_name.c_str(), long_path.c_str()) == expected);
}

void trade_windows() {
    using Field = pineforge::report::TradeTextV1;
    TextHost host;
    pineforge::Trade trade{};
    trade.entry_id = std::string(64000, 'a') + '\0' + std::string(8000, 'b');
    trade.exit_id = "Close entry(s) order " + trade.entry_id;
    trade.exit_comment = trade.exit_id;
    trade.exit_intent = pineforge::Trade::ExitIntent::CloseEntry;
    host.trades_.push_back(trade);
    host.open(trade.entry_id);
    const auto reference = host.presented_closed_trade(0);
    // A blank entry comment displays the entry id.
    assert(reference.entry_comment == trade.entry_id &&
           reference.exit_id == "Close entry(s) order " + trade.entry_id &&
           reference.exit_comment == reference.exit_id);
    constexpr std::size_t window = 257;
    std::size_t high = 0;
    std::string text;
    text.reserve(reference.exit_id.size());
    auto append = [&](std::string_view part) {
        high = std::max(high, part.size());
        text += part;
    };
    for (auto field : {Field::EntryId, Field::EntryComment, Field::ExitId, Field::ExitComment}) {
        text.clear();
        const auto bytes = measure([&] { host.visit_presented_closed_text(0, field, append, window); });
        assert(bytes <= pineforge::CacheDefaults::TextWindows::chunk_bytes && high <= window);
        assert(text == (field == Field::EntryId || field == Field::EntryComment
                       ? trade.entry_id : reference.exit_id));
    }
    for (auto field : {Field::EntryComment, Field::EntryId}) {
        text.clear();
        const auto bytes = measure([&] { host.visit_open_trade_entry(0, field, append, window); });
        assert(bytes == 0 && high <= window && text == trade.entry_id);
    }
    pineforge::report_sink::TradeFieldReader fields;
    const auto bytes = measure([&] {
        const auto numeric = host.prepare_sink_trade(0, fields);
        // The detached numeric row preserves the displayed bar indices.
        assert(numeric.entry_bar_index == reference.entry_bar_index &&
               numeric.exit_bar_index == reference.exit_bar_index);
        assert(numeric.entry_id.empty() && numeric.exit_id.empty() && numeric.exit_comment.empty());
        text.clear();
        fields(Field::ExitId, append);
    });
    // The optional field reader returns the settled close name without decoding a row.
    assert(bytes <= pineforge::CacheDefaults::TextWindows::chunk_bytes && text == reference.exit_id);

    // A field boundary can separate UTF-8 bytes, a control or an invalid byte.
    // Compare complete serialized records and trailers with the owning writer.
    const std::string label = std::string("a\0", 2) + "\xf0\x9f\x90\x8d\xff\"";
    const auto wire = [&](bool streamed) {
        int ends[2];
        assert(::pipe(ends) == 0);
        const pf_report_sink_fd_v1 descriptor{sizeof(pf_report_sink_fd_v1), 1, ends[1], "row"};
        pineforge::report_sink::LineWriter writer(descriptor);
        writer.write_header({});
        if (streamed) {
            writer.write_trade_fields(1, {}, 3, 4, [&](Field field, const auto& emit) {
                if (field == Field::ExitId) return emit("exit");
                if (field == Field::EntryId)
                    for (const char& byte : label) emit(std::string_view(&byte, 1));
            });
        } else writer.write_t(1, {}, 3, 4, label, "exit", "");
        writer.write_trailer();
        assert(::close(ends[1]) == 0);
        std::string result;
        char buffer[4096];
        for (;;) {
            const auto n = ::read(ends[0], buffer, sizeof buffer);
            if (n < 0 && errno == EINTR) continue;
            assert(n >= 0);
            if (!n) break;
            result.append(buffer, static_cast<std::size_t>(n));
        }
        assert(::close(ends[0]) == 0);
        return result;
    };
    assert(wire(true) == wire(false));
}

void array_window() {
    namespace detail = pineforge::detail;
    const auto shape = plain_row::in_row({});
    std::vector<std::byte> storage(512 * shape.page_bytes);
    detail::FixedMemoryScratchBacking backing({storage.data(), storage.size()}, shape.page_bytes);
    auto store = detail::o1::Store::open(shape, backing);
    pineforge::ScriptArray<std::string> array(*store);
    array.push(std::string(100000, 'x') + '\0' + "tail");
    const auto reference = array.get_i(-1);
    constexpr std::size_t window = 97;
    pineforge::ScriptCachePolicy policy;
    policy.string_chars = window;
    pineforge::ScriptCacheScope scope(policy);
    std::size_t high = 0;
    std::string output;
    output.reserve(reference.size());
    auto bytes = measure([&] {
        array.visit_string_i(-1, [&](std::string_view part) {
            high = std::max(high, part.size());
            output += part;
        });
    });
    assert(high <= window && bytes <= window && output == reference);
}

void clock_keys() {
    using namespace pineforge;
    const auto budget = CacheDefaults::calendar_text_bytes;
    const auto zone = "UTC+" + std::string(2 * budget, '0') + "1:00";
    const auto expected = session_period_open_ms(86400000, "UTC+1", "", CalendarPeriod::DAY);
    const auto actual = session_period_open_ms(86400000, zone, "", CalendarPeriod::DAY);
    // Bypassing the minute memo must use the same wall clock.
    assert(actual == expected && internal::calendar_key_bytes() <= 2 * budget);
    TimeframeAggregator feed("D", "1", "UTC", std::string(4 * budget, ' ') + "24x7");
    // The four feed clocks must not reserve oversized keys.
    assert(internal::calendar_key_bytes() <= 2 * budget);
}

void shared_calendar() {
    using namespace pineforge;
    const Bar rows[]{{1, 1, 1, 1, 1, 0}, {1, 1, 1, 1, 1, 86400000}};
    source::MultiDayFeeds feeds;
    feeds.days = 2;
    feeds.chart = rows;
    feeds.n_chart = 2;
    feeds.daily_chart = true;
    feeds.tz = "UTC";
    feeds.session = "24x7";
    auto reference = source::make_multi_day_period_source(feeds);
    const auto parsed = native_calendar::parse_session(feeds.session, feeds.tz);
    assert(reference && parsed);
    auto shared = std::make_shared<const native_calendar::SessionCalendar>(*parsed);
    std::vector<std::shared_ptr<TimeframeAggregator::PeriodSource>> partitions;
    for (int i = 0; i < 64; ++i) {
        auto part = source::make_multi_day_period_source(feeds, shared);
        assert(part && part->last_stamp() == reference->last_stamp());
        partitions.push_back(std::move(part));
    }
    // All partitions retain the same calendar.
    assert(shared.use_count() == 1 + static_cast<long>(partitions.size()));
}

void disk_key_window() {
    pineforge::detail::DiskIdTable<int> table;
    const auto common = std::string(100000, 'x') + '\0';
    const auto key = common + 'b';
    const auto at = table.insert(key, 1).first;
    table.insert(common + 'a', 2);
    table.insert(common + 'c', 3);
    const auto reference = table.key(at);
    std::string output;
    output.reserve(key.size());
    constexpr std::size_t window = 61;
    std::size_t high = 0;
    const auto bytes = measure([&] {
        // Matching past a long common prefix must compare binary bytes.
        assert(table.find(key) == at && !table.find(common));
        table.visit_key(at, [&](std::string_view part) {
            high = std::max(high, part.size());
            output += part;
        }, window);
    });
    assert(bytes <= pineforge::CacheDefaults::TextWindows::chunk_bytes && high <= window);
    assert(output == reference && output == key);
}

void companion_name() {
    namespace report = pineforge::report;
    pineforge::TradeLedger ledger;
    ledger.push_back(pineforge::Trade{});
    report::LedgerTradeSourceV1 source(ledger);
    const auto name = std::string(50000, '\n') + "\"\xf0\x9f\x90\x8d\xff";
    std::string reference, output;
    report::write_trade_text_companion_to([&](std::string_view chunk) { reference += chunk; },
                                          name, source, name.size());
    output.reserve(reference.size());
    constexpr std::size_t window = 7;
    const auto bytes = measure([&] {
        report::write_trade_text_companion_to([&](std::string_view chunk) { output += chunk; },
                                              name, source, window);
    });
    // Include the repeated name and the trailer.
    assert(bytes <= pineforge::CacheDefaults::TextWindows::chunk_bytes && output == reference);
    assert(output.find(pineforge::report_sink::escaped_string(name)) != output.npos);
}

void input_windows() {
    TextHost host;
    const auto value = std::string(100000, 'v') + '\0' + "tail";
    const auto fallback = std::string(80000, 'd');
    host.set_input("key", value);
    for (const std::string key : {"key", "absent"}) {
        const auto reference = host.get_input_string(key, fallback);
        std::string output;
        output.reserve(reference.size());
        constexpr std::size_t window = 29;
        std::size_t high = 0;
        const auto bytes = measure([&] {
            host.visit_input_string(key, fallback, [&](std::string_view part) {
                high = std::max(high, part.size());
                output += part;
            }, window);
        });
        assert(bytes == 0 && high <= window && output == reference);
    }
}
}

int main(int argc, char** argv) {
    if (!plain_row::read(argc, argv)) return 2;
    if (plain_row::on) {
        array_window(); // the only one with a store
        return 0;
    }
    decimal_scratch();
    borrowed_choices();
    setting_receipt();
    number_and_format_windows();
    calendar_format_window();
    split_window();
    scratch_text();
    calendar_inputs();
    offset_slices();
    sink_configuration();
    pineforge::source::RequestTextTestAccess::caller_text();
    trade_windows();
    array_window();
    clock_keys();
    shared_calendar();
    disk_key_window();
    companion_name();
    input_windows();
}
