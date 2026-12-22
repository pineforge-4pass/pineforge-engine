#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include <pineforge/detail/disk_resident_id_table.hpp>
#include <pineforge/source/market_admission.hpp>
#include "../src/quota_endpoints.hpp"
#include "../src/report_replay.hpp"
#include "../src/report_trade_rows.hpp"
#include "../src/live_report.hpp"
#include "../src/run_cache_diagnostics.hpp"
#include "../src/broker_state_hash_internal.hpp"
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/order_projection.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace {
namespace ad = pineforge::admission;
using namespace pineforge;

void require(bool condition) {
    if (!condition) throw std::runtime_error("shared store window or output mismatch");
}

// Compare the complete reflected field stream, including types, embedded
// zeroes, empty text and the original double representations.
struct Fields {
    std::string bytes;
    std::size_t largest = 0;
    void word(std::uint64_t value) {
        bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
    }
    void operator()(const ad::FieldPart& part) {
        if (!part.offset) {
            word(part.path.size());
            bytes.append(part.path);
            word(part.value.index());
            word(part.length);
        }
        if (const auto* text = std::get_if<std::string_view>(&part.value)) {
            largest = std::max(largest, text->size());
            bytes.append(*text);
        } else {
            std::visit([&](const auto& value) {
                bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
            }, part.value);
        }
    }
};

void admission_windows() {
    const auto run = [](std::size_t budget) {
        ad::Journal journal;
        const auto first = journal.next_sequence();
        const auto abandoned = journal.next_sequence();
        journal.abandon(abandoned);
        ad::ReviewEvent review;
        review.receipt.sequence = journal.next_sequence();
        ad::CommandEvent command;
        auto input = std::make_shared<ad::CommandObservation>();
        input->id = std::string(70000, 'x');
        input->command = first;
        command.observation = input;
        for (unsigned i = 0; i < 120; ++i) {
            ad::BookObservation row;
            row.id = std::string("a\0b", 3) + std::to_string(i);
            row.oca_name.assign(513, char(i));
            command.before.push_back(row);
            command.removed.push_back(i);
            review.book.push_back(row);
            review.reviewed.push_back(row);
            review.resolutions.push_back({i, ad::ResolutionKind::Rejected});
            review.causes.push_back(i);
        }
        journal.append(std::move(review));
        journal.append(std::move(command));
        ad::Journal copy(journal);
        Fields fields;
        copy.visit_events(budget, std::ref(fields));
        // 477, 478, 638–640, 642–648: transfer slices, no owning projection.
        require(fields.largest <= budget && !fields.bytes.empty()
                && !copy.resident_events() && !journal.resident_events());
        // D6: a late earlier command and its review have the original order and fold.
        require(!copy.has_unfinished_events() && copy.event_count() == 2
                && copy.folded_window().digest == journal.folded_window().digest);
        // D4: requesting the owning result still returns all fields.
        require(std::get<ad::CommandEvent>(copy.events().front()).observation->id == input->id
                && std::get<ad::ReviewEvent>(copy.events().back()).causes.back() == 119);
        ad::Draft draft;
        draft.bind(input);
        ad::visit_draft(draft, budget, std::ref(fields));
        // 649: the draft visitor uses the same bounded text transfer.
        require(fields.largest <= budget);
        return std::move(fields.bytes);
    };
    // Memory rule: a smaller page cannot change a field or its place.
    require(run(97) == run(65536));
}

void pending_sequences() {
    const auto run = [](std::size_t budget) {
        ad::Journal journal(budget);
        for (unsigned i = 0; i < 9000; ++i) journal.next_sequence();
        ad::Journal copy(journal);
        // 640: outstanding membership is the complement of the scratch index.
        require(!copy.resident_sequences() && !journal.resident_sequences());
        std::string ids;
        copy.reflect("j", [&](const ad::Field& field) {
            if (field.path.find("].sequence") != std::string::npos)
                ids += std::to_string(std::get<std::uint64_t>(field.value)) + ",";
        });
        // 640: unfinished allocations include both ends of the range.
        require(ids.find("1,2,") == 0 && ids.find("8999,9000,") != std::string::npos);
        return ids;
    };
    // D6: the reflected order does not depend on the cache.
    require(run(0) == run(65536));
}

void pair_keys() {
    const auto run = [](std::size_t budget) {
        detail::IdPairStore<std::uint64_t> table;
        table.fixture_use_memory_reference(budget);
        const std::string long_id(12000, 'x');
        for (unsigned i = 100; i; --i) table.insert_or_assign(std::to_string(i), i);
        table.insert_or_assign(long_id, 201);
        table.insert_or_assign(long_id, "", 202);
        table.insert_or_assign(long_id, std::string(10000, '\0'), 203);
        table.erase("50");
        table.insert_or_assign("20", 300);
        std::string output;
        table.visit_parts(budget, [&](bool second, std::size_t offset, std::string_view bytes,
                                      std::uint64_t value) {
            // 483–484: one fragment, with a separate empty second field.
            require(bytes.size() <= budget);
            if (!offset) output += (second ? "second" : "first") + std::to_string(value);
            output.append(bytes);
        });
        // 482: both the small fixture and disk overflow retain the last assignment.
        require(table.fixture_resident_bytes() <= budget && table.at("20") == 300
                && table.lookup(long_id, "") == 202 && !table.lookup("50"));
        return output;
    };
    // D6: fixture ordering and optional-key presence are observable.
    require(run(71) == run(1024 * 1024));
}

struct Fact {
    using Record = std::uint64_t;
    Record n;
    bool live;
    bool held() const { return live; }
    bool spillable() const { return !live; }
    Record retired_record() const { return n; }
    static Fact restore_record(Record n) { return {n,false}; }
};

void resident_ids() {
    const auto run = [](std::size_t budget) {
        detail::DiskResidentIdTable<Fact> table;
        table.set_resident_id_bytes(budget);
        for (unsigned i = 0; i < 300; ++i) {
            table.emplace(std::to_string(i), Fact{i,i < 3});
            // 485–487: include both directories and space for held membership.
            require(table.resident_id_bytes() <= budget);
        }
        std::string out;
        for (auto& row : table.held_rows()) out += row.first;
        // 487: live rows stay pinned across spills in insertion order.
        require(out == "012");
        for (auto& row : table.all_sorted()) {
            out += row.first + ":" + std::to_string(row.second.n);
            // 486: restoration goes through the same allowance as insertion.
            require(table.resident_id_bytes() <= budget);
        }
        return out;
    };
    // D1: changing the working window cannot change logical rows.
    require(run(4096) == run(1024 * 1024));
}

void endpoint_slots() {
    const auto run = [](std::size_t slots) {
        detail::QuotaEndpoints<int> cache(slots);
        auto owner = std::make_shared<int>(42);
        *cache.reserve({1,2,3}) = owner;
        int sum = 0;
        for (unsigned i = 4; i < 400; ++i) {
            auto next = std::make_shared<int>(i);
            auto* slot = cache.reserve({1,2,i});
            // 490: only one prior live owner remains at each admission.
            require(slot != nullptr);
            *slot = next;
            // 490: expiry frees a slot, a live alias never loses its identity.
            require(cache.size() <= slots && cache.find({1,2,3}) == owner);
            sum += *cache.find({1,2,i});
        }
        return sum;
    };
    // D1: endpoint selection is independent of spare slots.
    require(run(2) == run(500));
}

void replay_handles() {
    const auto run = [](std::size_t limit) {
        report::set_replay_handle_limit(limit);
        int a, b;
        report::install_replay(&a,std::make_unique<report::ReportReplay>("path","id"));
        std::string output;
        for (int i = 0; i < 80; ++i) {
            report::copy_replay(&a,&b);
            // 105: copies share the immutable strings, not the mutable writer.
            require(report::replay_handle_count() <= limit
                    && report::find_replay(&a) != report::find_replay(&b)
                    && &report::find_replay(&a)->path() == &report::find_replay(&b)->path());
            output += report::find_replay(&b)->path();
            report::erase_replay(&b);
        }
        report::erase_replay(&a);
        return output;
    };
    // D1: configuration survives slot reuse.
    require(run(2) == run(100));
    report::set_replay_handle_limit(CacheDefaults::replay_handle_limit);
}

void report_arrays() {
    const auto run = [](std::size_t budget) {
        internal::ReportRows<TraceEntryC> trace(1024,{budget},{},{});
        internal::ReportRows<const char*> names(1024,{budget},{},{});
        internal::ReportRows<SecurityDiagC> diagnostics(1024,{budget},{},{});
        for (int i = 0; i < 1024; ++i) {
            TraceEntryC entry{};
            entry.bar_index = i;
            entry.name_id = i;
            trace.append(entry);
            names.append(i % 2 ? "odd" : "even");
            SecurityDiagC diag{};
            diag.sec_id = 1024-i;
            diagnostics.append(diag);
        }
        ReportC report{};
        report.trace = trace.finish();
        report.trace_names = names.finish();
        report.security_diag = diagnostics.finish();
        // 90–92: all three writers publish through budgeted windows.
        require(trace.peak(report.trace) * sizeof(TraceEntryC) <= budget
                && names.peak(report.trace_names) * sizeof(const char*) <= budget
                && diagnostics.peak(report.security_diag) * sizeof(SecurityDiagC) <= budget);
        std::string output;
        for (int i = 0; i < 1024; ++i) {
            output += std::to_string(report.trace[i].bar_index);
            output += report.trace_names[report.trace[i].name_id];
            output += std::to_string(report.security_diag[i].sec_id);
        }
        BacktestEngine::free_report(&report);
        return output;
    };
    // D6: mapped and heap report arrays expose the same rows.
    require(run(128) == run(65536));
}

void recorded_columns() {
    const auto run = [](std::size_t budget) {
        detail::OutputColumn<double> series, constants;
        detail::OutputColumn<std::uint32_t> ordinals;
        detail::OutputColumn<std::uint8_t> written;
        detail::OutputColumn<TraceEntryC> trace;
        series.reset(budget,{},{});
        constants.reset(budget,{},{});
        ordinals.reset(budget,{},{});
        written.reset(budget,{},{});
        trace.reset(budget,{},{});
        std::string result;
        for (int i = 0; i < 1024; ++i) {
            series.push_back(i);
            constants.push_back(0);
            ordinals.push_back(0);
            written.push_back(0);
            trace.push_back({i,i,i%5,double(i)});
        }
        for (int i = 1023; i >= 0; --i) {
            series.set(i,series[i] + 1);
            if (i%3) {
                constants.set(i,trace[i].value);
                written.set(i,1);
            }
            ordinals.set(i,ordinals[i] + 2);
        }
        // 78–82: the disk prefix, including rewrites, has no resident row directory.
        require(series.resident_bytes() <= budget && constants.resident_bytes() <= budget
                && written.resident_bytes() <= budget && ordinals.resident_bytes() <= budget
                && trace.resident_bytes() <= budget);
        for (int i = 0; i < 1024; ++i) {
            result += std::to_string(series[i]) + ":" + std::to_string(ordinals[i]);
            if (written[i]) result += std::to_string(constants[i]);
            result += std::to_string(trace[i].name_id);
        }
        return result;
    };
    // Memory rule: slot order and last writes match the all-resident case.
    require(run(96) == run(65536));
}

void escaped_text() {
    const std::string input = std::string(32000,'\0') + "x\"\xf0\x9f\x98\x80\xff";
    const auto run = [&](std::size_t budget) {
        std::string output;
        report_sink::visit_escaped_string(input,budget,[&](std::string_view bytes) {
            // 115: even a six-byte escape can cross a transfer boundary.
            require(bytes.size() <= budget);
            output.append(bytes);
        });
        return output;
    };
    // D4: owning and both streamed spellings agree, including invalid UTF-8.
    require(run(3) == run(65536) && run(31) == report_sink::escaped_string(input));
}

class Recorder final : public source::PineStrategyHost {
public:
    Recorder() { declare_outputs(3,2,1); }
    void on_source_bar(const Bar&) override {}
    using BacktestEngine::open_quoted_position;
    using BacktestEngine::append_quoted_lot;
    using BacktestEngine::reset_position_state_to_flat;
    void emit_messages(const std::string& message) {
        set_outputs_enabled(true);
        output_run_begin();
        output_bar(100,200);
        output_event(0,1,"interim");
        output_event(1,2,message);
        output_event(0,3,"final");
    }
    void populate() {
        set_trace_enabled(true);
        set_outputs_enabled(true);
        output_run_begin();
        output_bar(10,20);
        for (int i = 0; i < 300; ++i) {
            trace(std::to_string(i)+std::string(500,'y'),i);
            output_event(1,i,std::string(500,'x'));
        }
        output_bar(10,21);
        for (int i = 0; i < 300; ++i) {
            trace(std::to_string(i)+std::string(500,'y'),i);
            output_event(1,i,std::to_string(i)+std::string(500,'z'));
        }
    }
    std::string read(std::size_t budget) const {
        // 76–78, 85–86: labels, trace rows and events have independent bounds.
        require(trace_names_.resident_bytes() <= budget && trace_buffer_.resident_bytes() <= budget
                && output_event_resident_bytes() <= budget);
        // 76, 85: repeated labels do not grow the dictionary; recalculation replaces the row.
        require(trace_names_.size() == 300 && output_events_len() == 300);
        std::string out;
        OutputEvent event;
        std::string_view text;
        output_event_view(0,event,text);
        const auto first = text;
        for (int i = 0; i < output_events_len(); ++i) {
            output_event_view(i,event,text);
            out.append(text);
            out += std::to_string(event.sequence) + ":" + std::to_string(event.ordinal_in_bar);
            out += trace_names_[trace_buffer_[i+300].name_id];
        }
        // D2: reading the last event cannot invalidate the first message.
        require(first == "0" + std::string(500,'z'));
        return out;
    }
};

void recorded_text() {
    const auto run = [](std::size_t bytes) {
        Recorder recorder;
        CacheDefaults config;
        config.name_cache_bytes = config.output_cache_bytes = bytes;
        recorder.set_cache_policy(config);
        recorder.populate();
        return recorder.read(bytes);
    };
    // D6: recurrence and equal-open rollback preserve ids and messages.
    require(run(65536) == run(1024*1024));
}

void live_suffix() {
    const auto run = [](std::size_t bytes, bool stream) {
        std::string output;
        report::LiveReportPatch patch;
        report::LiveReportVisitor visit;
        visit.trade = [&](std::size_t i, const pf_trade_t& row) {
            output += std::to_string(i)+":"+std::to_string(row.qty);
        };
        visit.security = [&](std::size_t i, const pf_security_diag_t& row) {
            output += std::to_string(i)+":"+std::to_string(row.sec_id);
        };
        visit.name = [&](std::size_t i, std::string_view row) {
            output += std::to_string(i);
            output.append(row);
        };
        patch.trades.offset = 13;
        report::PatchWriter writer{patch,stream ? &visit : nullptr};
        internal::ReportTradeRows trades(800,{bytes},{},{});
        for (int i = 0; i < 800; ++i) {
            TradeC row{};
            row.qty = i;
            trades.append(row);
        }
        std::unique_ptr<TradeC[],internal::ReportTradeRows::Deleter> rows(trades.finish());
        // 97: the presenter receives a contiguous suffix backed by a bounded batch.
        require(trades.peak(rows.get()) * sizeof(TradeC) <= bytes);
        for (int i = 0; i < 800; ++i) {
            pf_trade_t trade{};
            trade.qty = rows[i].qty;
            writer.trade(i+13,trade);
        }
        for (int i = 0; i < 300; ++i) {
            pf_security_diag_t security{};
            security.sec_id = i;
            writer.security(i,security);
        }
        for (int i = 0; i < 200; ++i) writer.name(i,std::string(500,char(i)));
        if (stream) {
            // 100,102,104: a visitor owns no suffix vectors.
            require(patch.trades.rows.empty() && patch.security.rows.empty() && patch.trace_names.rows.empty());
        } else {
            std::size_t i = patch.trades.offset;
            for (auto row : patch.trades.rows) visit.trade(i++,row);
            i = 0;
            for (auto row : patch.security.rows) visit.security(i++,row);
            i = 0;
            for (const auto& row : patch.trace_names.rows) visit.name(i++,row);
        }
        return output;
    };
    // D4: identical replacement positions, values, and all label bytes.
    require(run(256,true) == run(1024*1024,false));
}

void failure_fields() {
    const auto run = [](std::size_t budget) {
        RunFailureArgs supplied;
        for (int i = 0; i < 10000; ++i) supplied.emplace_back("line",i);
        std::string out;
        const auto collect = [&](std::string_view bytes) {
            // 118: escaping is independent of the transfer size.
            require(bytes.size() <= budget);
            out.append(bytes);
        };
        const auto code = RunFailureCode::no_data_request;
        auto stats = visit_failure_json(code,supplied,budget,collect);
        // 117: no match allocation or partial output before a count rejection.
        require(!stats.accepted && !stats.matched && out.empty());
        supplied = {{"line",12},{"function","request.financial"},{"call",std::string(24000,'\0')+"\""}};
        stats = visit_failure_json(code,supplied,budget,collect);
        const auto value = make_run_failure(code,supplied);
        // D6: all three declared arguments appear in the original canonical order.
        require(stats.accepted && stats.matched == 3 && value.args && *value.args == out);
        return out;
    };
    // 118: a long source field can cross multiple JSON pages.
    require(run(29) == run(65536));
}

void hash_order() {
    std::unordered_map<uint64_t,std::unordered_map<std::string,double>> outer;
    std::unordered_set<std::string> keys;
    for (unsigned i = 0; i < 9000; ++i) {
        const auto name = std::to_string(i) + std::string("\0\xff",2);
        outer[9000-i][name] = double(i);
        outer[0][name] = -double(i);
        keys.insert(name);
    }
    const auto run = [&](std::size_t bytes) {
        BrokerStateHashSink sink;
        const auto map_peak = hash_token_owned_map(sink,outer,bytes);
        const auto set_peak = hash_str_set(sink,keys,bytes);
        // 634–636: the optional sorting buffer holds only bounded addresses.
        require(map_peak <= bytes && set_peak <= bytes);
        return sink.h;
    };
    // D6: numerical outer and bytewise inner order give identical digest bytes.
    require(run(64) == run(1024*1024));
}

void synthetic_rows() {
    const auto run = [](std::size_t bytes) {
        OpenReportRowSource rows;
        rows.set_trade_view_cache_bytes(bytes);
        for (int i = 0; i < 450; ++i) {
            Trade row{};
            row.entry_id = std::to_string(i);
            row.entry_comment.assign(300,'x');
            row.pnl = i;
            row.open_at_end = true;
            rows.push_back(row);
        }
        std::string output;
        const auto before = detail::RunCacheDiagnostics::pinned_bytes();
        for (std::size_t i = rows.size(); i; i -= 3) {
            const auto& row = rows.materialize(i-1);
            // 72,73: no resident prefix; the view and row cache are bounded separately.
            require(rows.resident_views() <= 1 && rows.synthetic_cache_bytes() <= bytes
                    && row.entry_id == std::to_string(i-1) && row.open_at_end);
            require(detail::RunCacheDiagnostics::pinned_bytes()
                    == before + row.entry_comment.capacity() + 1);
            output += row.entry_comment + row.entry_id;
        }
        const auto pnl = rows.pnl();
        rows.clear();
        require(detail::RunCacheDiagnostics::pinned_bytes() == before);
        return std::make_pair(pnl,output);
    };
    // D6: detached row reads and ordered total agree across spill thresholds.
    require(run(0) == run(1024*1024));
}

void action_suffix() {
    const auto run = [](std::size_t budget) {
        detail::StreamActions queue;
        queue.prepare(1200,budget,{},{});
        for (unsigned i = 0; i < 1200; ++i) {
            StreamOrderAction action;
            action.sequence = i+1;
            action.closed_trade_index = i;
            action.order_id = std::to_string(i);
            queue.push_back(action);
        }
        for (unsigned i = 0; i < 1200; ++i)
            queue.comment(i,std::string(256,char(i)));
        std::string output;
        const auto first = queue.view(0);
        for (unsigned i = 0; i < 1200; ++i) {
            const auto row = queue.view(i);
            output += row.order_id;
            output.append(row.comment,256);
        }
        // 65, D2: retain the first view across arbitrary later reads and edits before publication.
        require(queue.resident_bytes() <= budget && std::string(first.order_id) == "0"
                && queue.at(1199).comment == std::string(256,char(1199)));
        return output;
    };
    // Memory rule: first published action and all refreshed comments agree.
    require(run(128) == run(1024*1024));
}

void projected_lots() {
    using namespace order_action;
    const auto run = [](std::size_t bytes) {
        ProjectedBook book(bytes);
        std::array<BookPlay,300> plays;
        for (unsigned i = 0; i < plays.size(); ++i) {
            plays[i].id = std::to_string(i);
            plays[i].units = {1};
            play_into_book(book,plays[i],[](double n) { return n == 0; });
        }
        BookPlay close{301,{-5},true,"99"};
        play_into_book(book,close,[](double n) { return n == 0; });
        // 632: the named lot goes first, then the oldest four.
        require(book.resident_bytes() <= bytes && book.size() == 295 && book[0].id == "4");
        std::string result;
        for (std::size_t i = 0; i < book.size(); ++i) result.append(book[i].id);
        return result;
    };
    // D1: the same ordered lot remainder with a short and a long window.
    require(run(96) == run(65536));
}

void projection_budget() {
    using namespace order_action;
    const auto run = [](std::size_t bytes) {
        PositionProjection projection;
        projection.set_order_cache_bytes(bytes);
        for (unsigned i = 1; i <= 100; ++i)
            projection.keep({i,{1},false,std::to_string(i)});
        const auto before = projection.adjustment();
        const auto baseline = detail::RunCacheDiagnostics::pinned_bytes();
        auto expanded = projection;
        expanded.keep({101,{1},false,std::string(bytes,'z')});
        // R2(a) 633: pin the extra text and play in the copy, including its adjustment.
        require(expanded.plays().size() == 101 && expanded.adjustment() == before + 1
                && expanded.plays().back().id == std::string(bytes,'z')
                && detail::RunCacheDiagnostics::pinned_bytes() > baseline);
        expanded.restore(0,0,101);
        // R2(a) 633: restore drops the retained vector and its charge.
        require(detail::RunCacheDiagnostics::pinned_bytes() == baseline);
        // 633: the original working book remains complete on an over-budget call.
        require(projection.resident_bytes() <= bytes && projection.plays().size() == 100
                && before == projection.adjustment());
        std::string out;
        for (const auto& play : projection.plays()) out += play.id;
        return out;
    };
    // D1: the admitted plays and their order depend only on the calls.
    require(run(16384) == run(65536));
}

void capture_payload() {
    const auto run = [](std::size_t budget) {
        ad::Journal journal;
        auto id = journal.reserve();
        ad::CommandObservation input;
        input.command = id.sequence();
        input.id.assign(128,'z');
        std::string result;
        std::vector<ad::BookObservation> before(12);
        for (auto& row : before) row.id.assign(500,'x');
        {
            ad::CommandCapture command(std::move(id),input,before,[&](ad::CommandEvent event) {
                result += event.observation->id;
                for (const auto& row : event.before) result += row.id;
            },budget);
            // 641,648: the call frame includes the before book and variable ids.
            require(command.resident_bytes() <= budget);
        }
        ad::ReviewEvent batch;
        auto review = journal.reserve();
        batch.receipt.sequence = review.sequence();
        batch.book = before;
        batch.reviewed = before;
        {
            ad::ReviewCapture capture(std::move(review),std::move(batch),[&](ad::ReviewEvent event) {
                for (const auto& row : event.resolutions) result += std::to_string(row.incarnation);
            },budget);
            for (unsigned i = 0; i < 100; ++i) capture.reject(i);
            // 646: rejected and paired outcomes use the same reservation.
            require(capture.resident_bytes() <= budget);
        }
        auto large = journal.reserve();
        input.command = large.sequence();
        input.oca_name.assign(budget,'a');
        {
            ad::CommandCapture oversized(std::move(large),input,{},[&](const auto& event) {
                // R2(a) 641,648: the full oversized group must reach completion.
                require(event.observation->oca_name == input.oca_name);
            },budget);
        }
        // R2(a): the completed call must release its allocation.
        require(!journal.has_unfinished_events());
        return result;
    };
    // D6: completion delivers identical names and ordered resolutions.
    require(run(65536) == run(1024*1024));
}

void pinned_ids() {
    const auto run = [](std::size_t bytes) {
        const auto baseline = detail::RunCacheDiagnostics::pinned_bytes();
        detail::DiskResidentIdTable<Fact> table;
        table.set_resident_id_bytes(bytes);
        std::string result;
        for (unsigned i = 0; i < 40; ++i) {
            const auto name = std::string(100,'q') + std::to_string(i);
            table.emplace(name,Fact{i,true});
        }
        // R2(a) 485–487: live keys, records and held membership survive pressure.
        require(table.held_size() == 40 && table.resident_size() == 40);
        // R2(a) 485–487: account for every byte in excess of the window once.
        require(detail::RunCacheDiagnostics::pinned_bytes() - baseline
                == table.resident_id_bytes() - std::min(bytes,table.resident_id_bytes()));
        for (const auto& row : table.held_rows()) result += row.first + std::to_string(row.second.n);
        table.clear();
        // R2(a) 485–487: no pin survives the removal of its row.
        require(detail::RunCacheDiagnostics::pinned_bytes() == baseline);
        return result;
    };
    // R2(a): equal rows through the pinned and all-resident paths.
    require(run(1) == run(65536));
}

void concurrent_endpoints() {
    const auto run = [](std::size_t slots) {
        const auto baseline = detail::RunCacheDiagnostics::pinned_bytes();
        detail::QuotaEndpoints<int> registry(slots);
        std::vector<std::shared_ptr<int>> owners;
        for (unsigned i = 0; i < 4100; ++i) {
            auto* entry = registry.reserve({10,11,i});
            // R2(a) 490: the 4097th distinct live socket is still admitted.
            require(entry != nullptr);
            owners.push_back(std::make_shared<int>(i));
            *entry = owners.back();
        }
        std::string result;
        // R2(a) 490: only the slots beyond the chosen allowance need overflow charges.
        require((detail::RunCacheDiagnostics::pinned_bytes() > baseline) == (owners.size() > slots));
        for (unsigned i = 0; i < owners.size(); ++i) {
            const auto owner = registry.find({10,11,i});
            // R2(a) 490: neither overflow nor cleanup may break sharing.
            require(owner == owners[i]);
            result += std::to_string(*owner);
        }
        owners.clear();
        registry.reserve({12,13,14});
        // R2(a) 490: sweeping expired slots releases the overflow.
        require(detail::RunCacheDiagnostics::pinned_bytes() == baseline);
        return result;
    };
    // R2(a): a small and a large registry agree for the same clients.
    require(run(4096) == run(8192));
}

void concurrent_replays() {
    const auto run = [](std::size_t slots) {
        report::set_replay_handle_limit(slots);
        const auto baseline = detail::RunCacheDiagnostics::pinned_bytes();
        std::array<int,5> keys{};
        report::install_replay(&keys[0],std::make_unique<report::ReportReplay>("path","id"));
        report::copy_replay(&keys[0],&keys[1]);
        report::install_replay(&keys[2],std::make_unique<report::ReportReplay>("other","id"));
        report::move_replay(&keys[1],&keys[3]);
        report::copy_replay(&keys[3],&keys[4]);
        // R2(a) 105: owners move without allocating another handle or changing config.
        require(report::replay_handle_count() == 4 && !report::find_replay(&keys[1])
                && &report::find_replay(&keys[4])->path() == &report::find_replay(&keys[0])->path());
        // R2(a) 105: a transfer does not duplicate the charge.
        require((detail::RunCacheDiagnostics::pinned_bytes() > baseline)
                == (report::replay_handle_count() > slots));
        std::string result;
        for (auto& key : keys) {
            if (const auto* replay = report::find_replay(&key)) result += replay->path();
            report::erase_replay(&key);
        }
        // R2(a) 105: all copied and moved registry owners were released.
        require(detail::RunCacheDiagnostics::pinned_bytes() == baseline);
        return result;
    };
    // R2(a) 105: both install and copy cross the former refusal point.
    require(run(1) == run(10));
    report::set_replay_handle_limit(CacheDefaults::replay_handle_limit);
}

void review_overflow() {
    const auto run = [](std::size_t budget, bool populate) {
        ad::Journal journal;
        auto allocation = journal.reserve();
        ad::ReviewEvent review;
        review.receipt.sequence = allocation.sequence();
        if (populate) {
            review.book.resize(40);
            review.book.front().id.assign(8192,'a');
            review.reviewed = review.book;
            review.causes.assign(200,42);
        }
        std::string result;
        const auto baseline = detail::RunCacheDiagnostics::pinned_bytes();
        {
            ad::ReviewCapture capture(std::move(allocation),std::move(review),
                [&](const auto& done) {
                    if (populate) result += done.reviewed.front().id + done.book.front().id;
                    for (auto cause : done.causes) result += std::to_string(cause);
                    for (const auto& r : done.resolutions)
                        result += std::to_string(r.incarnation)+":"+std::to_string(r.peer_incarnation);
                },budget);
            for (unsigned i = 1; i < 100; ++i) {
                capture.reject(i);
                capture.transaction(i,i+1,1,2,3);
            }
            // R2(a) 644–648: capacity growth updates the same frame charge.
            require(detail::RunCacheDiagnostics::pinned_bytes() - baseline
                == capture.resident_bytes() - std::min(budget,capture.resident_bytes()));
        }
        // R2(a): release the charge when completion returns.
        require(detail::RunCacheDiagnostics::pinned_bytes() == baseline);
        return result;
    };
    // R2(a) 644–648: both initial payload and late append overflow must complete.
    require(run(32,true) == run(1024*1024,true));
    // R2(a) 646: a previously empty review can cross its window on append alone.
    require(run(32,false) == run(1024*1024,false));
}

void command_snapshot_overflow() {
    const auto run = [](std::size_t budget) {
        ad::Journal journal;
        auto allocation = journal.reserve();
        ad::CommandObservation input;
        input.command = allocation.sequence();
        std::vector<ad::BookObservation> before(100);
        for (std::size_t i = 0; i < before.size(); ++i)
            before[i].id = std::string(512,char(i));
        std::string text;
        const auto baseline = detail::RunCacheDiagnostics::pinned_bytes();
        {
            ad::CommandCapture capture(std::move(allocation),input,std::move(before),
                [&](const auto& event) {
                    for (const auto& row : event.before) text += row.id;
                },budget);
            // R2(a) 641–642: count the before book and owned text above the target.
            require(detail::RunCacheDiagnostics::pinned_bytes() - baseline
                == capture.resident_bytes() - std::min(budget,capture.resident_bytes()));
        }
        // R2(a): the completed capture does not leave its snapshot charged.
        require(detail::RunCacheDiagnostics::pinned_bytes() == baseline);
        return text;
    };
    // R2(a) 641–642: every row and embedded zero survives a tiny snapshot allowance.
    require(run(1) == run(1024*1024));
}

void borrow_actions() {
    detail::StreamActions queue;
    const StreamOrderAction expected{1, 100, 7, false, true, 2, 3.5, "earlier", "first", 11, 5};
    queue.push_back(expected);
    StreamOrderAction large;
    large.order_id = "later";
    large.comment.assign(CacheDefaults::borrowed_output_bytes,'a');
    queue.push_back(large);
    const auto before = detail::RunCacheDiagnostics::pinned_bytes();
    const auto first = queue.at(0);
    const auto second = queue.at(1);
    const auto again = queue.at(0);
    const auto fields = [](const StreamOrderAction& a) {
        return std::tie(a.sequence, a.timestamp_ms, a.bar_index, a.is_entry, a.is_long,
                        a.quantity, a.price, a.order_id, a.comment, a.entry_incarnation,
                        a.closed_trade_index);
    };
    // The caller owns both copies of the first action and the whole 64 MiB comment.
    require(fields(first) == fields(expected) && fields(first) == fields(again)
            && second.comment == large.comment
            && detail::RunCacheDiagnostics::pinned_bytes() == before);
    queue.clear();
    require(detail::RunCacheDiagnostics::pinned_bytes() <= before);
}

void borrow_events() {
    Recorder recorder;
    const std::string message(CacheDefaults::borrowed_output_bytes,'b');
    recorder.emit_messages(message);
    const auto before = detail::RunCacheDiagnostics::pinned_bytes();
    const auto first = recorder.output_event_at(0);
    require(first && first->has_message && first->message == "interim");
    const auto expected = *first;
    const auto second = recorder.output_event_at(1);
    const auto again = recorder.output_event_at(0);
    const auto third = recorder.output_event_at(2);
    const auto fields = [](const BacktestEngine::OutputEvent& e) {
        return std::tie(e.sequence, e.output_index, e.bar_index, e.bar_open_ms, e.bar_close_ms,
                        e.ordinal_in_bar, e.phase, e.confirmed, e.value, e.message_hash64,
                        e.has_message, e.message);
    };
    // Reading the 64 MiB message leaves the caller's first event intact.
    require(second && again && third && fields(*first) == fields(expected)
            && fields(*first) == fields(*again)
            && second->message == message && third->message == "final"
            && detail::RunCacheDiagnostics::pinned_bytes() == before);
    // R2(c): ordinals are per output, sequences span all published messages.
    require(first->sequence == 1 && second->sequence == 2 && third->sequence == 3
            && first->ordinal_in_bar == 0 && second->ordinal_in_bar == 0 && third->ordinal_in_bar == 1);
    recorder.output_events_clear();
    require(detail::RunCacheDiagnostics::pinned_bytes() <= before);
}

void owning_strings() {
    using Budget = detail::RunCacheDiagnostics;
    Budget budget;
    const auto initial = Budget::pinned_bytes();
    const std::string id(400,'x'), comment(600,'y');
    {
        Recorder engine;
        const auto before = Budget::pinned_bytes();
        PyramidEntry lot{100,1,3,id,0,comment};
        require(Budget::pinned_bytes() == before);
        engine.open_quoted_position(PositionSide::LONG,lot,100);
        // R2(b) 55: both engine-owned strings, including terminators, count while live.
        require(budget.budget_bytes() >= before + id.size() + comment.size() + 2);
        const auto one = Budget::pinned_bytes() - before;
        engine.append_quoted_lot(lot,6,100);
        require(Budget::pinned_bytes() == before + 2*one);
        engine.reset_position_state_to_flat();
        require(Budget::pinned_bytes() == before);
        engine.open_quoted_position(PositionSide::LONG,lot,100);
    }
    // R2(b) 55: destruction releases the owning lot.
    require(Budget::pinned_bytes() == initial);
    {
        TradeLedger ledger;
        Trade trade{};
        trade.entry_id = trade.exit_id = id;
        trade.entry_comment = trade.exit_comment = comment;
        ledger.push_back(trade);
        const auto before = Budget::pinned_bytes();
        {
            auto detached = ledger.read(0);
            require(detached.entry_id == id && detached.exit_comment == comment
                    && Budget::pinned_bytes() == before);
            const auto& stored = ledger.materialize(0);
            // R2(b) 64: the engine retains all four fields, independent of ledger pages.
            const auto held = Budget::pinned_bytes();
            require(held >= before + 2*(id.size()+comment.size()+2));
            Trade second = stored;
            require(second.entry_id == id && second.exit_comment == comment
                    && Budget::pinned_bytes() == held);
            ledger.resize(0);
            require(second.entry_comment == comment && Budget::pinned_bytes() == before);
        }
        // R2(b) 64: neither detached value leaves a charge.
        require(Budget::pinned_bytes() == before);
    }
    {
        // Packed decode with no view cache: only the last borrowed row is held.
        TradeLedger ledger(2);
        ledger.set_materialized_cache_bytes(0);
        Trade trade{};
        trade.entry_id.assign(32,'x');
        ledger.push_back(trade);
        ledger.push_back(Trade{});
        const auto before = Budget::pinned_bytes();
        const auto& held = ledger.materialize(0);
        require(held.entry_id == trade.entry_id
                && Budget::pinned_bytes() == before + held.entry_id.capacity() + 1);
        ledger.materialize(1);
        require(Budget::pinned_bytes() == before);
    }
    {
        RunFailureArgs args{{"call",comment}};
        auto copy = args;
        // R2(b) 116: independent argument copies both own their bytes.
        require(Budget::pinned_bytes() >= initial + 2*(comment.size()+1));
        copy.clear();
        // R2(b) 116: only the original argument now contributes text.
        require(Budget::pinned_bytes() == initial + args.front().text.capacity()+1);
    }
    // R2(b) 116: releasing the final argument releases the last charge.
    require(Budget::pinned_bytes() == initial);
    {
        Recorder recorder;
        const auto before = Budget::pinned_bytes();
        note_run_failure(recorder,comment,RunFailureCode::engine_invariant);
        // R2(b) 119: the engine and consumer retain separate exact copies.
        require(Budget::pinned_bytes() >= before + 2*(comment.size()+1) && recorder.last_error() == comment);
        clear_run_failure(recorder);
        // R2(b) 119: reset releases both buffers and their charges.
        require(Budget::pinned_bytes() == before && recorder.last_error().empty());
    }
    // R2(b): no retained charge across owner lifetimes.
    require(Budget::pinned_bytes() == initial);
}

void identity_window() {
    const auto run = [](std::size_t bytes) {
        OwnedStorage walk(bytes);
        std::array<int,4500> objects{};
        for (auto& value : objects) {
            // R2(b) 488: allocation and type claims at the same address are distinct.
            require(walk.claim(&value) && walk.visit(value));
            walk.payload(sizeof(value));
        }
        for (auto it = objects.rbegin(); it != objects.rend(); ++it) {
            // R2(b) 488: exact duplicate detection across spilled pages.
            require(!walk.claim(&*it) && !walk.visit(*it));
        }
        const auto usage = walk.usage();
        // R2(b) 488: the optional directory respects the configured byte window.
        require(usage.complete() && walk.identity_cache_bytes() <= bytes);
        return usage.storage_bytes();
    };
    // R2(b): scratch workspace is separate from the allocations being observed.
    require(run(512) == run(512*1024));
}
}

int main() {
    admission_windows();
    pending_sequences();
    pair_keys();
    resident_ids();
    endpoint_slots();
    replay_handles();
    report_arrays();
    recorded_columns();
    escaped_text();
    recorded_text();
    live_suffix();
    failure_fields();
    hash_order();
    synthetic_rows();
    action_suffix();
    projected_lots();
    projection_budget();
    capture_payload();
    pinned_ids();
    concurrent_endpoints();
    concurrent_replays();
    review_overflow();
    command_snapshot_overflow();
    borrow_actions();
    borrow_events();
    owning_strings();
    identity_window();
}
