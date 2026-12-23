#pragma once
// The numbers that a run with requests gives to its inputs, to the bars of its chart and
// to the calculations of its requests. Later numbers go on from them, and the check
// number of the run folds every one of them, so all of them come back.
//
// There are a few for each bar, and most go on in even steps. So of a row only the change
// of its step is written, and of rows that go on in the same step only how many they are.
//
// pine_strategy_host.cpp includes this at its end, the only place that knows how the
// numbers are kept.
#include <pineforge/save/value.hpp>

namespace pineforge::save {

using source::PineStrategyHost;
PF_SAVED_BY_HAND(PineStrategyHost::RequestChartCaller, open_ms, caller, interval_index, input_interval_index, close_ms);
PF_SAVED_BY_HAND(PineStrategyHost::RequestCallerKey, kind, first, second, third, occurrence, text);
PF_NEVER_SAVED(PineStrategyHost::BarCallers, "how the newest rows lie in memory; each row is saved by itself");
PF_NEVER_SAVED(PineStrategyHost::RequestCallerIds::Run, "rows in even steps, joined again as they come in");
PF_NEVER_SAVED(PineStrategyHost::RequestCallerIds::Frozen, "how older rows lie in a work file; each is saved by itself");
PF_SAVED_BY_HAND(PineStrategyHost::ChartCallerPrefix, rows, bars);
PF_SAVED_NONE(PineStrategyHost::ChartCallerPrefix, "a loaded run keeps its older bars with the numbers that lie far back",
              count, edits, changed, read);
PF_SAVED_BY_HAND(PineStrategyHost::RequestCallerIds, bars_, runs_, frozen_, last_input_, last_open_);
PF_SAVED_NOT(PineStrategyHost::RequestCallerIds, hint_, "a guess where a search begins");
PF_SAVED_NOT(PineStrategyHost::RequestCallerIds, generation_, "for a borrowed row, and none is out between two inputs");
PF_SAVED_NOT(PineStrategyHost::RequestCallerIds, limit_, "the memory rule of the run");

// The last two openings that each request has been given. The flags of its session ask for them.
PF_SAVED(PineStrategyHost::RequestedSession::Neighbours, current, before);
PF_SAVED_BY_HAND(PineStrategyHost::RequestedSession, delivered);
PF_SAVED_NOT(PineStrategyHost::RequestedSession, calendar, "from the settings");
PF_SAVED_NONE(PineStrategyHost::RequestedSession, "the last answers, kept to spare a question", frame, seconds, memo,
              missing, next_missing, site, at, flags);
PF_SAVED_NOT(PineStrategyHost::RequestedSession, openings, "of another symbol, and a live run reads no bar of one");
PF_NEVER_SAVED(PineStrategyHost::RequestedSession::MissingBar, "an answer that is kept to spare a question");

} // namespace pineforge::save

namespace pineforge {
namespace {

// The kind of a row and its five words. A bar of the chart has the kind 0, a key its own.
using CallerRow = std::array<std::uint64_t, 6>;
constexpr std::uint64_t kNoMoreCallers = 255;

class CallerRowsWriter {
    save::Writer& out_;
    CallerRow last_{}, step_{};
    std::uint64_t even_ = 0; // how many rows went on in the same step

    // Seven bits to a byte, the lowest first.
    void small(std::uint64_t value) {
        for (; value > 127; value >>= 7) out_.number(static_cast<std::uint8_t>(value | 128));
        out_.number(static_cast<std::uint8_t>(value));
    }

public:
    explicit CallerRowsWriter(save::Writer& out) : out_(out) {}
    void add(const CallerRow& row) {
        CallerRow change;
        bool even = true;
        for (std::size_t i = 0; i < row.size(); ++i) {
            change[i] = row[i] - last_[i] - step_[i];
            even = even && !change[i];
        }
        last_ = row;
        if (even) {
            ++even_;
            return;
        }
        small(std::exchange(even_, 0));
        for (std::size_t i = 0; i < row.size(); ++i) {
            step_[i] += change[i];
            // The sign goes to the lowest bit, so that a small change stays small.
            small((change[i] << 1) ^ (change[i] >> 63 ? ~std::uint64_t{0} : 0));
        }
    }
};

template<class Take>
void read_caller_rows(save::Reader& in, Take take) {
    const auto small = [&in] {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const auto byte = in.number<std::uint8_t>();
            value |= static_cast<std::uint64_t>(byte & 127) << shift;
            if (byte < 128) return value;
        }
        throw save::Refused("the saved state holds a number of a request that can't be");
    };
    CallerRow row{}, step{};
    const auto go_on = [&row, &step] {
        for (std::size_t i = 0; i < row.size(); ++i) row[i] += step[i];
    };
    for (;;) {
        for (auto even = small(); even; --even) {
            go_on();
            take(row);
        }
        for (auto& one : step) {
            const auto change = small();
            one += (change >> 1) ^ (change & 1 ? ~std::uint64_t{0} : 0);
        }
        go_on();
        if (row[0] == kNoMoreCallers) return;
        take(row);
    }
}

} // namespace

// First the bars of the chart, then the keys in their order, then the last openings.
void source::PineStrategyHost::save_request_callers(save::Writer& out) const {
    using Past = BarCallers::Retired;
    out.number(request_next_caller_);
    out.number(request_caller_ids_.last_input());

    CallerRowsWriter rows(out);
    const auto add = [&rows](std::uint8_t kind, const Past::Words& row) {
        rows.add({kind, row[0], row[1], row[2], row[3], row[4]});
    };
    const auto add_all = [&add](std::uint8_t kind, const Past::History& past) {
        past.walk([&add, kind](const Past::Words& row) { add(kind, row); });
    };
    const auto& bars = request_caller_ids_.bars();
    const Past* past = bars ? bars->retired.get() : nullptr;
    if (past) add_all(0, past->chart_rows);
    request_chart_prefix_.walk([&add](const RequestChartCaller* charts, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) add(0, Past::pack(charts[i]));
        return true;
    });
    for (const auto& chart : request_chart_callers_) add(0, Past::pack(chart));

    if (past) add_all(1, past->input_rows);
    request_caller_ids_.for_each([&](const RequestCallerKey& key, std::int64_t second, std::uint64_t caller) {
        if (past && key.kind > 1) {
            add_all(2, past->open_rows);
            past = nullptr;
        }
        add(key.kind, Past::pack(key, second, caller));
    });
    if (past) add_all(2, past->open_rows);
    rows.add({kNoMoreCallers});

    const auto& session = chart_clock_.request;
    save::write(out, session ? session->delivered : decltype(session->delivered)());
}

// All that can't change any more goes to the numbers that lie far back.
void source::PineStrategyHost::load_request_callers(save::Reader& in) {
    using Past = BarCallers::Retired;
    reset_request_delivery_state();
    request_next_caller_ = in.number<std::uint64_t>();
    const auto last_input = in.number<std::int64_t>();
    const auto past = std::make_shared<Past>();
    auto& chart = request_chart_callers_;
    const auto beside = RequestCallerIds::beside_window(pine_security_states_.size() + foreign_security_sites_.size());
    read_caller_rows(in, [&](const CallerRow& row) {
        const auto kind = static_cast<std::uint8_t>(row[0]);
        const Past::Words words{row[1], row[2], row[3], row[4], row[5]};
        if (kind == 0) {
            // Only the last bar of the chart can still change.
            if (!chart.empty()) past->chart_rows.append(*this, Past::pack(chart.back()));
            chart.assign(1, Past::chart(words));
        } else if (kind == 1 && Past::number(words[0]) < last_input) {
            past->input_rows.append(*this, words);
        } else if (kind == 2 && !chart.empty() && Past::number(words[0]) < chart.back().open_ms) {
            past->open_rows.append(*this, words);
        } else {
            request_caller_ids_.emplace(Past::unpack(words, kind), words[4], beside);
        }
    });
    if (const auto& bars = request_caller_ids_.bars()) bars->retired = past;

    // What the start has kept there goes, its answers about the one bar that it had, too.
    chart_clock_.request = std::make_shared<RequestedSession>(syminfo_);
    save::read(in, chart_clock_.request->delivered);
}

} // namespace pineforge
