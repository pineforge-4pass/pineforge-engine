// Check distinct admission paths and the orders visible after placement.
#include "l8d_twin_support.hpp"
#include "admission_mutation_walk.hpp"

#include <cmath>
#include <cstdio>
#include <map>
#include <memory>

using namespace pineforge;
using namespace pineforge::l8d_test;

namespace {
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); } } while (0)
using Fields = std::map<std::string, admission::FieldValue>;

Fields reflected(const admission::Journal& journal) {
    Fields result;
    journal.reflect("journal", [&](const admission::Field& field) {
        CHECK(result.emplace(field.path, field.value).second);
    });
    return result;
}

class ModelBook final : public source::L4dPineHost {
public:
    ModelBook() { configure_pine_strategy(fixed_config()); }
    admission::Journal& journal() { return adapter_.admission_journal; }
    std::vector<FixtureIntentRow> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, 110.0, 3.0);
        const auto original = standing_place("A");
        CHECK(original != 0);
        strategy_entry("A", true, missing, 111.0, 2.0);
        CHECK(standing_place("A") > original);
        CHECK(pending_order_count() == 1);
        rows = source_pending_view();
    }
};

void retained_observations() {
    using namespace admission;
    ModelBook host;
    auto& journal = host.journal();
    Fields original;
    std::uint64_t baseline = 0;
    std::size_t count = 0;
    // Rebuild before every change: a journal may already have folded its prefix.
    for (std::size_t i = 0; i <= count; ++i) {
        journal.reset();
        auto input = std::make_shared<CommandObservation>();
        input->command = journal.next_sequence();
        input->bar = 0;
        input->original_sizing = SizingObservation{10, 1000, 100, 100, 1};
        CommandEvent event;
        event.observation = input;
        event.outcome = Outcome::Admitted;
        event.admitted_incarnation = 1;
        event.before.emplace_back();
        auto& peer = event.before.front();
        peer.incarnation = 2;
        peer.buy = true;
        std::vector<admission_mutation::Mutation> changes;
        const std::string path = "journal.events[0]";
        admission_mutation::walk(input->configuration, path + ".observation.configuration", changes);
        admission_mutation::walk(*input->original_sizing, path + ".observation.original_sizing", changes);
        admission_mutation::walk(peer.buy, path + ".before[0].buy", changes);
        admission_mutation::walk(peer.prices, path + ".before[0].prices", changes);
        if (i == 0) count = changes.size();
        CHECK(changes.size() == count && count > 0);
        if (changes.size() != count) return;
        if (i) changes[i - 1].apply();
        journal.append(std::move(event));
        const auto fields = reflected(journal);
        const auto hash = host.broker_state_hash();
        if (i == 0) {
            original = fields;
            baseline = hash;
        } else {
            const auto& key = changes[i - 1].path;
            CHECK(original.count(key) && fields.count(key) && fields.at(key) != original.at(key));
            CHECK(hash != baseline);
        }
    }
}

// A default entry has no written quantity but does have executable units.
class DefaultEntry final : public source::L4dPineHost {
public:
    DefaultEntry() { configure_pine_strategy(fixed_config()); }
    std::vector<pf_pending_order_v1_t> rows;
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("A", true, missing, missing, missing);
        const auto& pending = source_pending_view();
        // Rule 18: the fixed default is made at the call and the waiting row
        // shows it, default_qty_value units. expectation corrected: NaN -> that.
        CHECK(pending.size() == 1 && pending.front().qty == fixed_config().default_qty_value);
        rows = pending_rows(this);
    }
};

void default_entry_observation() {
    DefaultEntry book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    const auto* row = find(book.rows, "A");
    CHECK(row != nullptr);
    if (!row) return;
    CHECK(row->pine_frozen_market_instruction_kind == 1);
    // Rule 18: the view shows the default_qty_value units made at the call;
    // the requested-quantity slot copies it. expectation corrected: NaN -> that.
    CHECK(row->is_long && row->qty == fixed_config().default_qty_value);
    CHECK(row->market_admission_observation_requested_quantity == fixed_config().default_qty_value);
    double units = missing;
    int close_only = -1, partition = -1;
    CHECK(book.probe_fill_qty(0, 100, &units, &close_only, &partition) == 0);
    // main's value: AT_FILL labels the fixed default alone, still one executable unit.
    CHECK(!close_only && units == fixed_config().default_qty_value);
    CHECK(partition == PF_FILL_QTY_PARTITION_AT_FILL);
}

class RestingDefault final : public source::L4dPineHost {
public:
    RestingDefault() {
        auto config = fixed_config(1000, 100);
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.margin_long = 0;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1.0);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("waiting", true, 80, missing, missing);
        strategy_entry("short", false, missing, missing, 10);
    }
};

void liquidation_keeps_the_call_size() {
    const Bar bars[] = {point(100, 60'000), point(100, 120'000), point(150, 180'000)};
    RestingDefault book;
    book.run(bars, 3, "1", "1");
    // Rule 21: the short needs 1500 against 500. Four times six steps takes all ten.
    CHECK(book.last_error().empty() && book.trade_count() == 1 && book.live_position_size() == 0
          && book.get_trade(0).exit_comment == "Margin call" && book.get_trade(0).qty == 10);
    const auto rows = pending_rows(&book);
    const auto* row = find(rows, "waiting");
    // Rule 18: the resting limit keeps floor(1000 / 80), even after the loss.
    CHECK(rows.size() == 1 && row && row->sizing_equity == 1000
          && row->frozen_default_qty == 12 && row->qty == 12);
}
} // namespace

int main() {
    retained_observations();
    ModelBook book; const Bar bar = point(100, 60'000); book.run(&bar, 1);
    CHECK(book.last_error().empty());
    CHECK(!book.rows.empty());
    CHECK(book.rows.back().id == "A");
    CHECK(book.rows.back().qty == 2.0);
    default_entry_observation();
    liquidation_keeps_the_call_size();
    return failures == 0 ? 0 : 1;
}
