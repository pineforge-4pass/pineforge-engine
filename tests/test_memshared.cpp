#include <pineforge/cache_policy.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include "../src/quota_endpoints.hpp"
#include "../src/report_replay.hpp"
#include "../src/report_trade_rows.hpp"
#include "../src/live_report.hpp"
#include "../src/run_cache_diagnostics.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace {
using namespace pineforge;

void require(bool condition) {
    if (!condition) throw std::runtime_error("shared store window or output mismatch");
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
    pair_keys();
    endpoint_slots();
    replay_handles();
    report_arrays();
    recorded_columns();
    escaped_text();
    recorded_text();
    live_suffix();
    failure_fields();
    synthetic_rows();
    action_suffix();
    concurrent_endpoints();
    concurrent_replays();
    borrow_actions();
    borrow_events();
    owning_strings();
    identity_window();
}
