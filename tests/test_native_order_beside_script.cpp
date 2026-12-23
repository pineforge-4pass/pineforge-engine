// SPDX-License-Identifier: Apache-2.0
// A host's call to the engine's native queue beside its script's calls comes
// back with an answer, and the run goes on to its end. What the call sends
// trades with the script's lot or waits, and what names no order changes
// nothing.
#include <cstddef>
#include <iostream>
#include <utility>
#include <vector>

#include "entry_amount_fixture.hpp"

namespace {
using namespace pineforge;
namespace no = native_order;

// It tells whether the answer is the one the row is about.
using Call = bool (*)(NativeStrategyHost&);
struct Row {
    const char* name;
    Call call;
    double held; // at the end. The script holds 5 units at the call.
    std::size_t waiting;
};

no::Request order(no::OrderIntent intent, no::Trigger trigger = no::Market{}) {
    no::Request request;
    request.intent = std::move(intent);
    request.trigger = std::move(trigger);
    request.label = "own";
    return request;
}
bool accepted(const no::SubmitResult& answer) {
    return answer.status == no::SubmitStatus::Accepted && answer.handle;
}

const Row rows[] = {
    {"a market order",
     [](NativeStrategyHost& host) { return accepted(host.submit(order(no::Transact{1}))); }, 6, 0},
    {"a limit order",
     [](NativeStrategyHost& host) { return accepted(host.submit(order(no::Transact{1}, no::Limit{50}))); },
     5, 1},
    {"a close",
     [](NativeStrategyHost& host) { return accepted(host.submit(order(no::Flatten{}))); }, 0, 0},
    {"a replacement of nothing",
     [](NativeStrategyHost& host) {
         return host.replace(no::RequestHandle{}, order(no::Transact{1})).status == no::ReplaceStatus::InvalidHandle;
     }, 5, 0},
    {"a cancel of nothing",
     [](NativeStrategyHost& host) {
         return host.cancel(no::RequestHandle{}).status == no::CancelStatus::InvalidHandle;
     }, 5, 0},
    {"another price for nothing",
     [](NativeStrategyHost& host) {
         return host.reprice(no::RequestHandle{}, 50).status == no::ReplaceStatus::InvalidHandle;
     }, 5, 0},
    {"another price for a limit order",
     [](NativeStrategyHost& host) {
         const auto sent = host.submit(order(no::Transact{1}, no::Limit{50}));
         return accepted(sent) && host.reprice(*sent.handle, 100).status == no::ReplaceStatus::Replaced;
     }, 6, 0},
    {"a cancel of every order", [](NativeStrategyHost& host) { return host.cancel_all() == 0; }, 5, 0},
    {"a cancel by comment", [](NativeStrategyHost& host) { return host.cancel_where("own") == 0; }, 5, 0},
};

// Enters on the first bar and holds that lot when it makes the row's call on
// the second one.
struct Script final : entry_amount::Host {
    explicit Script(Call made) : Host(entry_amount::Amount::Fixed), call(made) {}
    using Host::signed_position_size;

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) entry("script", true);
        if (last_bar == 1) answered = call(*this);
    }

    Call call;
    bool answered = false;
};
} // namespace

int main() {
    const std::vector<Bar> bars = {entry_amount::flat(0, 100), entry_amount::flat(1, 100),
                                   entry_amount::flat(2, 100), entry_amount::flat(3, 100)};
    bool ok = true;
    for (const auto& row : rows) {
        Script script(row.call);
        const bool completed = script.completed(bars);
        const double held = script.signed_position_size();
        const std::size_t waiting = script.native_working_requests().size();
        if (completed && script.answered && held == row.held && waiting == row.waiting) continue;
        ok = false;
        std::cerr << "FAIL " << row.name << (completed ? "" : ": the run ended early")
                  << (script.answered ? "" : ": another answer") << ", holds " << held << " of " << row.held
                  << ", waiting " << waiting << " of " << row.waiting << " ('" << script.last_error() << "')\n";
    }
    return ok ? 0 : 1;
}
