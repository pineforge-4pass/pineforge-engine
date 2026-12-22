#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <pineforge/native_order.hpp>
#include <pineforge/source/market_admission.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "../src/native_execution_consumer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>

namespace {
using namespace pineforge;

struct Sample {
    std::size_t bytes;
    bool matches;
};

// Record just the operation under test, after constructing its backing store.
template<class Read>
Sample measure(Read read) {
    struct Recording {
        Recording() { global_allocation::recording = true; }
        ~Recording() { global_allocation::recording = false; }
    } recording;
    const auto before = global_allocation::live_bytes;
    const bool matches = read();
    return {global_allocation::live_bytes - before, matches};
}

bool check(const char* name, std::size_t n, Sample (*sample)(std::size_t)) {
    const auto first = sample(n);
    const auto second = sample(2 * n);
    // Allow one small scratch page for lazy initialization.
    constexpr std::size_t allowance = 4096;
    const auto delta = std::max(first.bytes, second.bytes) - std::min(first.bytes, second.bytes);
    if (first.matches && second.matches && delta <= allowance) return true;
    std::cerr << "FAIL " << name << ": N=" << first.bytes << " bytes, 2N="
              << second.bytes << " bytes";
    if (!first.matches || !second.matches)
        std::cerr << "; NOT COMPARED: incomplete run or readback, N=" << first.matches
                  << "/1, 2N=" << second.matches << "/1";
    std::cerr << '\n';
    return false;
}

Sample journal(std::size_t count) {
    // The explicit window starts on scratch with the very first record.
    admission::Journal rows(512);
    for (std::size_t i = 0; i < count; ++i) {
        admission::ReviewEvent event;
        event.receipt.sequence = rows.next_sequence();
        event.open_price = 100 + i;
        event.causes.push_back(i);
        rows.append(std::move(event));
    }
    return measure([&] {
        const auto& events = rows.events();
        if (events.size() != count) return false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto* event = std::get_if<admission::ReviewEvent>(&events[i]);
            if (!event || event->receipt.sequence != i + 1 || event->open_price != 100 + i
                || event->causes.size() != 1 || event->causes.front() != i) return false;
        }
        return true;
    });
}

Sample cohorts(std::size_t count) {
    namespace no = native_order;
    no::WorkingRequestCore core({"members", 1});
    std::uint64_t number = 1, ordinal = 1;
    no::Request request{no::Transact{1}, "waiting", ""};
    request.trigger = no::Limit{10};
    const auto origin = core.submit(request, 0, number, ordinal).handle.value();
    for (std::size_t i = 0; i < count; ++i) core.cohort_add(core.cohort_open(), origin);
    return measure([&] {
        const auto& receipts = core.cohort_receipts();
        const auto& rosters = core.nonempty_cohorts();
        if (receipts.size() != count || rosters.size() != count
            || core.cohort_receipt_view().capacity() >= count) return false;
        auto row = rosters.begin();
        for (std::size_t i = 0; i < count; ++i, ++row) {
            const auto& receipt = receipts[i];
            if (receipt.operation != no::CohortReceiptOperation::Add
                || receipt.status != no::CohortReceiptStatus::Applied
                || receipt.cohort.value != i + 1 || !(receipt.origin == origin)
                || row->first != i + 1 || !(row->second.handle == receipt.cohort)
                || row->second.origins.size() != 1 || !(row->second.origins.front() == origin))
                return false;
        }
        return true;
    });
}

struct Live : source::PineStrategyHost {
    std::size_t count = 0;
    Sample result{};
    Sample exercise(std::size_t n) {
        count = n;
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        CacheDefaults policy;
        policy.ta_history_pages = CacheCapacity{0};
        CacheDefaults::NativeWindows windows;
        windows.diagnostic_cache_bytes = 512;
        policy.apply_native(*this, windows);
        const Bar bar{100, 100, 100, 100, 1, 1704067200000LL};
        run(&bar, 1, "1", "1");
        result.matches &= last_run_status() == 0 && last_error().empty();
        return result;
    }
};

struct Warnings final : Live {
    void on_source_bar(const Bar&) override {
        auto& consumer = NativeExecutionConsumer::bound(*this);
        result = measure([&] {
            std::string expected = "[";
            const char* first = nullptr;
            for (std::size_t i = 0; i < count; ++i) {
                const std::string args = "{\"n\":" + std::to_string(i) + "}";
                consumer.record_live_run_warning(static_cast<int>(i), "notice", args);
                if (i) expected += ',';
                expected += "{\"args\":" + args + ",\"code\":\"notice\"}";
                const auto* current = NativeExecutionConsumer::run_warnings_of(*this);
                if (!i) first = current;
                if (current != expected + "]") return false;
            }
            return first && std::string(first) == R"([{"args":{"n":0},"code":"notice"}])";
        });
    }
};

struct Settings final : Live {
    void on_source_bar(const Bar&) override {
        result = measure([&] {
            set_input("discarded", "old");
            clear_inputs();
            for (std::size_t i = 0; i < count; ++i) {
                set_input("first", std::to_string(i));
                set_input("second", std::to_string(i + 1));
                const auto key = "value-" + std::to_string(i);
                set_input(key, "old");
                set_input(key, std::to_string(i));
                set_syminfo_metadata("quantity", i);
                set_trade_start_time(i);
                if (!add_session_holiday(20240101 + static_cast<int>(i % 28))) return false;
            }
            set_syminfo_metadata("account_currency_fx", 2);
            if (!set_account_currency_fx_scalar(3)) return false;
            set_syminfo_metadata("account_currency_fx", 4);
            set_syminfo_metadata("mincontract", 5);
            set_syminfo_metadata("mincontract", 0);
            source::StrategyOverrides pair, size;
            pair.slippage = 2;
            pair.default_qty_value = 3;
            set_strategy_override(pair);
            size.default_qty_value = 4;
            set_strategy_override(size);
            return get_input_string("first", "") == "" && syminfo_.session_holidays.empty();
        });
    }

    bool installed() const {
        if (get_input_string("discarded", "") != "" ||
            get_input_string("first", "") != std::to_string(count - 1) ||
            get_input_string("second", "") != std::to_string(count) ||
            get_syminfo_metadata("quantity") != count - 1 ||
            trade_start_time_ != static_cast<std::int64_t>(count - 1) ||
            get_syminfo_metadata("mincontract") != 0 || qty_step_ != 5 ||
            fixture_configuration().slippage != 2 || fixture_configuration().default_qty_value != 4 ||
            account_currency_fx_ != 4 || syminfo_.session_holidays.size() != count) return false;
        for (std::size_t i = 0; i < count; ++i) {
            if (syminfo_.session_holidays[i] != 20240101 + static_cast<int>(i % 28)
                || get_input_string("value-" + std::to_string(i), "") != std::to_string(i))
                return false;
        }
        return true;
    }
};
}

int main() {
    bool ok = check("journal", 128, journal);
    const CacheDefaults::NativeWindows policy;
    const auto rows = 1 + std::max(policy.order_cache_bytes / sizeof(native_order::RequestHandle),
                                   policy.request_window_bytes / sizeof(native_order::CohortReceipt));
    ok &= check("cohorts", rows, cohorts);
    ok &= check("warnings", 128, [](std::size_t n) { return Warnings{}.exercise(n); });
    ok &= check("settings", 4096, [](std::size_t n) {
        Settings host;
        auto sample = host.exercise(n);
        sample.matches &= host.installed();
        return sample;
    });
    return ok ? 0 : 1;
}
